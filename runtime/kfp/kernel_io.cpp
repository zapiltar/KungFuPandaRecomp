// Kernel-level file I/O for Kung Fu Panda: NtCreateFile/NtReadFile/... over the
// extracted disc (read-only) and a per-user writable folder (cache:, saves).
//
// Guest paths seen on retail titles: "game:\x", "d:\x", "\Device\Cdrom0\x",
// "cache:\x", "\Device\Harddisk0\Partition1\x". Disc lookups are case-insensitive
// through an index built at startup, so this works on case-sensitive Android storage.
#include <stdafx.h>
#include <kernel/function.h>
#include <cpu/guest_thread.h>
#include <kernel/xdm.h>
#include <kernel/memory.h>
#include <user/paths.h>
#include "kernel_io.h"

namespace fs = std::filesystem;

constexpr uint32_t STATUS_END_OF_FILE_          = 0xC0000011;
constexpr uint32_t STATUS_NO_SUCH_FILE_         = 0xC000000F;
constexpr uint32_t STATUS_OBJECT_NAME_NOT_FOUND_ = 0xC0000034;
constexpr uint32_t STATUS_OBJECT_PATH_NOT_FOUND_ = 0xC000003A;
constexpr uint32_t STATUS_OBJECT_NAME_COLLISION_ = 0xC0000035;
constexpr uint32_t STATUS_ACCESS_DENIED_        = 0xC0000022;
constexpr uint32_t STATUS_INVALID_HANDLE_       = 0xC0000008;
constexpr uint32_t STATUS_INVALID_PARAMETER_    = 0xC000000D;
constexpr uint32_t STATUS_NO_MORE_FILES_        = 0x80000006;
constexpr uint32_t STATUS_BUFFER_OVERFLOW_      = 0x80000005;
constexpr uint32_t STATUS_NOT_IMPLEMENTED_      = 0xC0000002;

// CreateDisposition
// Create dispositions and results come from winnt.h on Windows; same values as the Xbox kernel.
#ifndef FILE_SUPERSEDE
enum : uint32_t { FILE_SUPERSEDE = 0, FILE_OPEN = 1, FILE_CREATE = 2, FILE_OPEN_IF = 3, FILE_OVERWRITE = 4, FILE_OVERWRITE_IF = 5 };
#endif
// IoStatusBlock.Information for creates
#ifndef FILE_SUPERSEDED
enum : uint32_t { FILE_SUPERSEDED = 0, FILE_OPENED = 1, FILE_CREATED = 2, FILE_OVERWRITTEN = 3 };
#endif
#ifndef FILE_DIRECTORY_FILE
constexpr uint32_t FILE_DIRECTORY_FILE = 0x1;
#endif
constexpr uint32_t GUEST_FILE_ATTRIBUTE_READONLY = 0x01;
constexpr uint32_t GUEST_FILE_ATTRIBUTE_DIRECTORY = 0x10;
constexpr uint32_t GUEST_FILE_ATTRIBUTE_NORMAL = 0x80;

#pragma pack(push, 1)
struct X_FILE_NETWORK_OPEN_INFORMATION
{
    be<uint64_t> CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    be<uint64_t> AllocationSize, EndOfFile;
    be<uint32_t> FileAttributes;
    be<uint32_t> Pad;
};
struct X_FILE_BASIC_INFORMATION
{
    be<uint64_t> CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    be<uint32_t> FileAttributes;
    be<uint32_t> Pad;
};
struct X_FILE_STANDARD_INFORMATION
{
    be<uint64_t> AllocationSize, EndOfFile;
    be<uint32_t> NumberOfLinks;
    uint8_t DeletePending, Directory;
    uint8_t Pad[2];
};
struct X_FILE_DIRECTORY_INFORMATION
{
    be<uint32_t> NextEntryOffset, FileIndex;
    be<uint64_t> CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    be<uint64_t> EndOfFile, AllocationSize;
    be<uint32_t> FileAttributes, FileNameLength;
    char FileName[1];
};
struct X_FILE_FS_SIZE_INFORMATION
{
    be<uint64_t> TotalAllocationUnits, AvailableAllocationUnits;
    be<uint32_t> SectorsPerAllocationUnit, BytesPerSector;
};
struct X_FILE_FS_DEVICE_INFORMATION { be<uint32_t> DeviceType, Characteristics; };
struct X_FILE_FS_ATTRIBUTE_INFORMATION
{
    be<uint32_t> FileSystemAttributes, MaximumComponentNameLength, FileSystemNameLength;
    char FileSystemName[8];
};
#pragma pack(pop)

// ---------------------------------------------------------------- path resolution

namespace
{
    std::mutex g_indexMutex;
    std::unordered_map<std::string, fs::path> g_discIndex;   // lowercase "levels/foo.lxb" -> real path
    std::atomic<uint32_t> g_fileOpens{0};

    std::string Lower(std::string s)
    {
        for (auto& c : s) c = (char)std::tolower((unsigned char)c);
        return s;
    }

    std::string Normalise(std::string_view in)
    {
        std::string s(in);
        std::replace(s.begin(), s.end(), '\\', '/');
        while (!s.empty() && s.front() == '/') s.erase(s.begin());
        // collapse "a//b" and strip trailing slash
        std::string out;
        for (char c : s) if (!(c == '/' && !out.empty() && out.back() == '/')) out += c;
        while (!out.empty() && out.back() == '/') out.pop_back();
        return out;
    }

    enum class Root { Disc, User, Unknown };

    // Splits a guest path into (root, relative path).
    std::pair<Root, std::string> Classify(std::string_view guest)
    {
        std::string p = Normalise(guest);
        std::string lp = Lower(p);

        static const std::pair<const char*, Root> prefixes[] = {
            { "device/cdrom0/", Root::Disc }, { "device/cdrom0", Root::Disc },
            { "device/harddisk0/partition1/", Root::User }, { "device/harddisk0/partition1", Root::User },
            { "device/harddisk0/cache0/", Root::User }, { "device/harddisk0/cache1/", Root::User },
        };
        for (auto& [pre, root] : prefixes)
            if (lp.rfind(pre, 0) == 0)
                return { root, p.substr(strlen(pre)) };

        auto colon = p.find(':');
        if (colon != std::string::npos)
        {
            std::string drive = lp.substr(0, colon);
            std::string rest = Normalise(p.substr(colon + 1));
            if (drive == "game" || drive == "d" || drive == "dvd" || drive == "media")
                return { Root::Disc, rest };
            return { Root::User, drive + "/" + rest };   // cache:, e:, hdd:, update:, ...
        }
        return { Root::Disc, p };   // bare relative path
    }

    fs::path UserRoot()
    {
        fs::path p = GetUserPath();
        if (p.empty()) p = GetGamePath().parent_path() / "user";
        return p;
    }

    std::optional<fs::path> LookupDisc(const std::string& rel)
    {
        std::lock_guard lock(g_indexMutex);
        if (rel.empty()) return GetGamePath();
        auto it = g_discIndex.find(Lower(rel));
        if (it == g_discIndex.end()) return std::nullopt;
        return it->second;
    }

    std::string GuestString(const XANSI_STRING* s)
    {
        if (!s || !s->Buffer.get()) return {};
        return std::string(s->Buffer.get(), s->Length.get());
    }

    uint64_t ToFileTime(fs::file_time_type t)
    {
        // Close enough for game logic: seconds since 1601 in 100 ns units.
        auto sys = std::chrono::time_point_cast<std::chrono::seconds>(t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        return uint64_t(sys.time_since_epoch().count()) * 10000000ull + 116444736000000000ull;
    }
}

// ---------------------------------------------------------------- file objects

struct GuestFile final : KernelObject
{
    fs::path hostPath;
    std::string guestPath;
    std::fstream stream;
    bool isDirectory = false;
    bool writable = false;
    uint64_t position = 0;
    std::vector<fs::directory_entry> dirEntries;
    size_t dirCursor = 0;
    bool dirListed = false;
    std::atomic<int> refs{1};

    uint32_t Wait(uint32_t) override { return STATUS_SUCCESS; }   // files are always "signaled"

    uint64_t Size()
    {
        std::error_code ec;
        return isDirectory ? 0 : fs::file_size(hostPath, ec);
    }
};

static GuestFile* AsFile(uint32_t handle)
{
    // 0xFFFFFFxx are pseudo-handles (current process/thread, "no root directory"...).
    if (handle == 0 || handle >= 0xFFFFFF00 || !IsKernelObject(handle)) return nullptr;
    return dynamic_cast<GuestFile*>(GetKernelObject(handle));
}

void KfpIndexDisc(const fs::path& gameDir)
{
    std::lock_guard lock(g_indexMutex);
    g_discIndex.clear();
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(gameDir, ec))
    {
        auto rel = fs::relative(e.path(), gameDir, ec).generic_string();
        g_discIndex.emplace(Lower(rel), e.path());
    }
    LOGF("indexed {} disc entries under {}", g_discIndex.size(), gameDir.string());
}

static void Complete(XIO_STATUS_BLOCK* io, uint32_t status, uint32_t info)
{
    if (io)
    {
        io->Status = status;
        io->Information = info;
    }
}

static uint32_t OpenCommon(be<uint32_t>* FileHandle, uint32_t DesiredAccess, XOBJECT_ATTRIBUTES* Attributes,
                           XIO_STATUS_BLOCK* IoStatusBlock, uint32_t CreateDisposition, uint32_t CreateOptions)
{
    std::string name = GuestString(Attributes ? Attributes->Name.get() : nullptr);

    // Relative to an open directory handle?
    if (Attributes && Attributes->RootDirectory.get() != 0)
        if (auto* dir = AsFile(Attributes->RootDirectory.get()))
            name = dir->guestPath + "/" + name;

    auto [root, rel] = Classify(name);
    bool wantsWrite = (DesiredAccess & 0x40000000) || (DesiredAccess & 0x2) || CreateDisposition != FILE_OPEN;
    fs::path host;
    uint32_t info = FILE_OPENED;

    if (root == Root::Disc)
    {
        auto found = LookupDisc(rel);
        if (!found)
        {
            LOGF_WARNING("not found: \"{}\"", name);
            Complete(IoStatusBlock, STATUS_OBJECT_NAME_NOT_FOUND_, 0);
            return STATUS_OBJECT_NAME_NOT_FOUND_;
        }
        if (wantsWrite && CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF)
        {
            LOGF_WARNING("write to disc refused: \"{}\" disp {}", name, CreateDisposition);
            Complete(IoStatusBlock, STATUS_ACCESS_DENIED_, 0);
            return STATUS_ACCESS_DENIED_;
        }
        host = *found;
        wantsWrite = false;
    }
    else
    {
        host = UserRoot() / rel;
        std::error_code ec;
        bool exists = fs::exists(host, ec);
        bool dirWanted = CreateOptions & FILE_DIRECTORY_FILE;
        switch (CreateDisposition)
        {
        case FILE_OPEN:
            if (!exists) { Complete(IoStatusBlock, STATUS_OBJECT_NAME_NOT_FOUND_, 0); return STATUS_OBJECT_NAME_NOT_FOUND_; }
            break;
        case FILE_CREATE:
            if (exists) { Complete(IoStatusBlock, STATUS_OBJECT_NAME_COLLISION_, 0); return STATUS_OBJECT_NAME_COLLISION_; }
            info = FILE_CREATED;
            break;
        case FILE_OPEN_IF: info = exists ? FILE_OPENED : FILE_CREATED; break;
        case FILE_OVERWRITE:
            if (!exists) { Complete(IoStatusBlock, STATUS_OBJECT_NAME_NOT_FOUND_, 0); return STATUS_OBJECT_NAME_NOT_FOUND_; }
            info = FILE_OVERWRITTEN; break;
        default: info = exists ? FILE_OVERWRITTEN : FILE_CREATED; break;
        }
        if (!exists || info == FILE_OVERWRITTEN)
        {
            fs::create_directories(dirWanted ? host : host.parent_path(), ec);
            if (!dirWanted) { std::ofstream touch(host, std::ios::binary | std::ios::trunc); }
        }
    }

    auto* file = CreateKernelObject<GuestFile>();
    file->hostPath = host;
    file->guestPath = name;
    std::error_code ec;
    file->isDirectory = fs::is_directory(host, ec);
    file->writable = wantsWrite;
    if (!file->isDirectory)
    {
        auto mode = std::ios::binary | std::ios::in | (wantsWrite ? std::ios::out : std::ios::openmode{});
        file->stream.open(host, mode);
        if (!file->stream.is_open())
        {
            LOGF_ERROR("host open failed: {}", host.string());
            DestroyKernelObject(file);
            Complete(IoStatusBlock, STATUS_ACCESS_DENIED_, 0);
            return STATUS_ACCESS_DENIED_;
        }
    }

    *FileHandle = GetKernelHandle(file);
    Complete(IoStatusBlock, STATUS_SUCCESS, info);
    g_fileOpens++;
    LOGF("open \"{}\" -> {}{} handle 0x{:X}", name, file->isDirectory ? "[dir] " : "", host.filename().string(), FileHandle->get());
    return STATUS_SUCCESS;
}

uint32_t KfpNtCreateFile(be<uint32_t>* FileHandle, uint32_t DesiredAccess, XOBJECT_ATTRIBUTES* Attributes,
                         XIO_STATUS_BLOCK* IoStatusBlock, be<uint64_t>* AllocationSize, uint32_t FileAttributes,
                         uint32_t ShareAccess, uint32_t CreateDisposition, uint32_t CreateOptions)
{
    return OpenCommon(FileHandle, DesiredAccess, Attributes, IoStatusBlock, CreateDisposition, CreateOptions);
}

uint32_t KfpNtOpenFile(be<uint32_t>* FileHandle, uint32_t DesiredAccess, XOBJECT_ATTRIBUTES* Attributes,
                       XIO_STATUS_BLOCK* IoStatusBlock, uint32_t ShareAccess, uint32_t OpenOptions)
{
    return OpenCommon(FileHandle, DesiredAccess, Attributes, IoStatusBlock, FILE_OPEN, OpenOptions);
}

static void SignalEvent(uint32_t eventHandle);

static uint32_t ReadAt(GuestFile* f, uint8_t* dst, uint32_t length, be<int64_t>* ByteOffset, uint32_t& got)
{
    uint64_t off = (ByteOffset && ByteOffset->get() >= 0) ? (uint64_t)ByteOffset->get() : f->position;
    f->stream.clear();
    f->stream.seekg((std::streamoff)off);
    f->stream.read((char*)dst, length);
    got = (uint32_t)f->stream.gcount();
    f->position = off + got;
    return (got == 0 && length != 0) ? STATUS_END_OF_FILE_ : STATUS_SUCCESS;
}

uint32_t KfpNtReadFile(uint32_t FileHandle, uint32_t Event, uint32_t ApcRoutine, uint32_t ApcContext,
                       XIO_STATUS_BLOCK* IoStatusBlock, void* Buffer, uint32_t Length, be<int64_t>* ByteOffset)
{
    auto* f = AsFile(FileHandle);
    if (!f || f->isDirectory) { Complete(IoStatusBlock, STATUS_INVALID_HANDLE_, 0); return STATUS_INVALID_HANDLE_; }
    if (ApcRoutine) LOGF_WARNING("APC read completion not supported (routine 0x{:X})", ApcRoutine);

    uint32_t got = 0;
    uint32_t status = ReadAt(f, (uint8_t*)Buffer, Length, ByteOffset, got);
    Complete(IoStatusBlock, status, got);
    SignalEvent(Event);
    return status;
}

uint32_t KfpNtReadFileScatter(uint32_t FileHandle, uint32_t Event, uint32_t ApcRoutine, uint32_t ApcContext,
                              XIO_STATUS_BLOCK* IoStatusBlock, be<uint32_t>* SegmentArray, uint32_t Length,
                              be<int64_t>* ByteOffset)
{
    auto* f = AsFile(FileHandle);
    if (!f || f->isDirectory) { Complete(IoStatusBlock, STATUS_INVALID_HANDLE_, 0); return STATUS_INVALID_HANDLE_; }

    // Each segment is one 4 KB page.
    uint32_t total = 0, status = STATUS_SUCCESS;
    be<int64_t> off = (ByteOffset && ByteOffset->get() >= 0) ? ByteOffset->get() : (int64_t)f->position;
    for (uint32_t i = 0; total < Length; i++)
    {
        uint32_t chunk = std::min<uint32_t>(0x1000, Length - total), got = 0;
        status = ReadAt(f, (uint8_t*)g_memory.Translate(SegmentArray[i].get()), chunk, &off, got);
        total += got;
        off = off.get() + got;
        if (got < chunk) break;
    }
    if (total) status = STATUS_SUCCESS;
    Complete(IoStatusBlock, status, total);
    SignalEvent(Event);
    return status;
}

uint32_t KfpNtWriteFile(uint32_t FileHandle, uint32_t Event, uint32_t ApcRoutine, uint32_t ApcContext,
                        XIO_STATUS_BLOCK* IoStatusBlock, const void* Buffer, uint32_t Length, be<int64_t>* ByteOffset)
{
    auto* f = AsFile(FileHandle);
    if (!f || !f->writable) { Complete(IoStatusBlock, STATUS_ACCESS_DENIED_, 0); return STATUS_ACCESS_DENIED_; }
    uint64_t off = (ByteOffset && ByteOffset->get() >= 0) ? (uint64_t)ByteOffset->get() : f->position;
    f->stream.clear();
    f->stream.seekp((std::streamoff)off);
    f->stream.write((const char*)Buffer, Length);
    f->stream.flush();
    f->position = off + Length;
    Complete(IoStatusBlock, STATUS_SUCCESS, Length);
    SignalEvent(Event);
    return STATUS_SUCCESS;
}

static void FillTimes(fs::path const& p, be<uint64_t>& c, be<uint64_t>& a, be<uint64_t>& w, be<uint64_t>& ch)
{
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    uint64_t ft = ec ? 0 : ToFileTime(t);
    c = ft; a = ft; w = ft; ch = ft;
}

static uint32_t Attributes(const fs::path& p, bool isDir, bool disc)
{
    if (isDir) return GUEST_FILE_ATTRIBUTE_DIRECTORY | (disc ? GUEST_FILE_ATTRIBUTE_READONLY : 0);
    return disc ? GUEST_FILE_ATTRIBUTE_READONLY : GUEST_FILE_ATTRIBUTE_NORMAL;
}

uint32_t KfpNtQueryInformationFile(uint32_t FileHandle, XIO_STATUS_BLOCK* IoStatusBlock, void* FileInformation,
                                   uint32_t Length, uint32_t FileInformationClass)
{
    auto* f = AsFile(FileHandle);
    if (!f) { Complete(IoStatusBlock, STATUS_INVALID_HANDLE_, 0); return STATUS_INVALID_HANDLE_; }
    uint64_t size = f->Size();
    bool disc = !f->writable && Classify(f->guestPath).first == Root::Disc;

    switch (FileInformationClass)
    {
    case 4: // FileBasicInformation
    {
        auto* i = (X_FILE_BASIC_INFORMATION*)FileInformation;
        FillTimes(f->hostPath, i->CreationTime, i->LastAccessTime, i->LastWriteTime, i->ChangeTime);
        i->FileAttributes = Attributes(f->hostPath, f->isDirectory, disc);
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    case 5: // FileStandardInformation
    {
        auto* i = (X_FILE_STANDARD_INFORMATION*)FileInformation;
        i->AllocationSize = (size + 0xFFF) & ~0xFFFull;
        i->EndOfFile = size;
        i->NumberOfLinks = 1;
        i->DeletePending = 0;
        i->Directory = f->isDirectory;
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    case 14: // FilePositionInformation
        *(be<uint64_t>*)FileInformation = f->position;
        Complete(IoStatusBlock, STATUS_SUCCESS, 8);
        return STATUS_SUCCESS;
    case 34: // FileNetworkOpenInformation
    {
        auto* i = (X_FILE_NETWORK_OPEN_INFORMATION*)FileInformation;
        FillTimes(f->hostPath, i->CreationTime, i->LastAccessTime, i->LastWriteTime, i->ChangeTime);
        i->AllocationSize = (size + 0xFFF) & ~0xFFFull;
        i->EndOfFile = size;
        i->FileAttributes = Attributes(f->hostPath, f->isDirectory, disc);
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    default:
        LOGF_WARNING("unsupported class {} on \"{}\"", FileInformationClass, f->guestPath);
        Complete(IoStatusBlock, STATUS_NOT_IMPLEMENTED_, 0);
        return STATUS_NOT_IMPLEMENTED_;
    }
}

uint32_t KfpNtSetInformationFile(uint32_t FileHandle, XIO_STATUS_BLOCK* IoStatusBlock, void* FileInformation,
                                 uint32_t Length, uint32_t FileInformationClass)
{
    auto* f = AsFile(FileHandle);
    if (!f) { Complete(IoStatusBlock, STATUS_INVALID_HANDLE_, 0); return STATUS_INVALID_HANDLE_; }
    switch (FileInformationClass)
    {
    case 14: // FilePositionInformation
        f->position = ((be<uint64_t>*)FileInformation)->get();
        Complete(IoStatusBlock, STATUS_SUCCESS, 0);
        return STATUS_SUCCESS;
    case 19: // FileAllocationInformation
    case 20: // FileEndOfFileInformation
        if (f->writable)
        {
            std::error_code ec;
            f->stream.flush();
            fs::resize_file(f->hostPath, ((be<uint64_t>*)FileInformation)->get(), ec);
        }
        Complete(IoStatusBlock, STATUS_SUCCESS, 0);
        return STATUS_SUCCESS;
    default:
        LOGF_WARNING("unsupported class {} on \"{}\"", FileInformationClass, f->guestPath);
        Complete(IoStatusBlock, STATUS_SUCCESS, 0);
        return STATUS_SUCCESS;
    }
}

uint32_t KfpNtQueryFullAttributesFile(XOBJECT_ATTRIBUTES* Attributes_, X_FILE_NETWORK_OPEN_INFORMATION* Info)
{
    std::string name = GuestString(Attributes_ ? Attributes_->Name.get() : nullptr);
    auto [root, rel] = Classify(name);
    fs::path host;
    if (root == Root::Disc)
    {
        auto found = LookupDisc(rel);
        if (!found) { LOGF("no \"{}\"", name); return STATUS_OBJECT_NAME_NOT_FOUND_; }
        host = *found;
    }
    else
    {
        host = UserRoot() / rel;
        std::error_code ec;
        if (!fs::exists(host, ec)) return STATUS_OBJECT_NAME_NOT_FOUND_;
    }
    std::error_code ec;
    bool isDir = fs::is_directory(host, ec);
    uint64_t size = isDir ? 0 : fs::file_size(host, ec);
    FillTimes(host, Info->CreationTime, Info->LastAccessTime, Info->LastWriteTime, Info->ChangeTime);
    Info->AllocationSize = (size + 0xFFF) & ~0xFFFull;
    Info->EndOfFile = size;
    Info->FileAttributes = Attributes(host, isDir, root == Root::Disc);
    return STATUS_SUCCESS;
}

uint32_t KfpNtQueryVolumeInformationFile(uint32_t FileHandle, XIO_STATUS_BLOCK* IoStatusBlock, void* FsInformation,
                                         uint32_t Length, uint32_t FsInformationClass)
{
    switch (FsInformationClass)
    {
    case 3: // FileFsSizeInformation
    {
        auto* i = (X_FILE_FS_SIZE_INFORMATION*)FsInformation;
        i->TotalAllocationUnits = 0x100000;
        i->AvailableAllocationUnits = 0x80000;
        i->SectorsPerAllocationUnit = 8;
        i->BytesPerSector = 0x200;
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    case 4: // FileFsDeviceInformation
    {
        auto* i = (X_FILE_FS_DEVICE_INFORMATION*)FsInformation;
        i->DeviceType = 0x2; // CD-ROM
        i->Characteristics = 0;
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    case 5: // FileFsAttributeInformation
    {
        auto* i = (X_FILE_FS_ATTRIBUTE_INFORMATION*)FsInformation;
        i->FileSystemAttributes = 0;
        i->MaximumComponentNameLength = 255;
        i->FileSystemNameLength = 4;
        memcpy(i->FileSystemName, "GDFX", 4);
        Complete(IoStatusBlock, STATUS_SUCCESS, sizeof(*i));
        return STATUS_SUCCESS;
    }
    default:
        LOGF_WARNING("unsupported fs class {}", FsInformationClass);
        Complete(IoStatusBlock, STATUS_NOT_IMPLEMENTED_, 0);
        return STATUS_NOT_IMPLEMENTED_;
    }
}

static bool MaskMatch(std::string_view mask, std::string_view name)
{
    // Case-insensitive '*' and '?' matching.
    if (mask.empty() || mask == "*" || mask == "*.*") return true;
    size_t m = 0, n = 0, star = std::string::npos, back = 0;
    while (n < name.size())
    {
        if (m < mask.size() && (mask[m] == '?' || std::tolower((unsigned char)mask[m]) == std::tolower((unsigned char)name[n]))) { m++; n++; }
        else if (m < mask.size() && mask[m] == '*') { star = m++; back = n; }
        else if (star != std::string::npos) { m = star + 1; n = ++back; }
        else return false;
    }
    while (m < mask.size() && mask[m] == '*') m++;
    return m == mask.size();
}

uint32_t KfpNtQueryDirectoryFile(uint32_t FileHandle, uint32_t Event, uint32_t ApcRoutine, uint32_t ApcContext,
                                 XIO_STATUS_BLOCK* IoStatusBlock, X_FILE_DIRECTORY_INFORMATION* Info, uint32_t Length,
                                 XANSI_STRING* FileMask, uint32_t RestartScan)
{
    auto* f = AsFile(FileHandle);
    if (!f || !f->isDirectory) { Complete(IoStatusBlock, STATUS_INVALID_HANDLE_, 0); return STATUS_INVALID_HANDLE_; }
    std::string mask = GuestString(FileMask);
    if (!f->dirListed || RestartScan)
    {
        f->dirEntries.clear();
        std::error_code ec;
        for (auto& e : fs::directory_iterator(f->hostPath, ec))
            if (MaskMatch(mask, e.path().filename().string()))
                f->dirEntries.push_back(e);
        f->dirCursor = 0;
        f->dirListed = true;
    }
    if (f->dirCursor >= f->dirEntries.size())
    {
        Complete(IoStatusBlock, STATUS_NO_MORE_FILES_, 0);
        SignalEvent(Event);
        return STATUS_NO_MORE_FILES_;
    }

    auto& e = f->dirEntries[f->dirCursor];
    std::string fname = e.path().filename().string();
    uint32_t need = (uint32_t)(offsetof(X_FILE_DIRECTORY_INFORMATION, FileName) + fname.size());
    if (need > Length) { Complete(IoStatusBlock, STATUS_BUFFER_OVERFLOW_, 0); return STATUS_BUFFER_OVERFLOW_; }
    f->dirCursor++;

    std::error_code ec;
    bool isDir = e.is_directory(ec);
    uint64_t size = isDir ? 0 : e.file_size(ec);
    memset(Info, 0, need);
    FillTimes(e.path(), Info->CreationTime, Info->LastAccessTime, Info->LastWriteTime, Info->ChangeTime);
    Info->EndOfFile = size;
    Info->AllocationSize = (size + 0xFFF) & ~0xFFFull;
    Info->FileAttributes = Attributes(e.path(), isDir, !f->writable);
    Info->FileNameLength = (uint32_t)fname.size();
    memcpy(Info->FileName, fname.data(), fname.size());
    Complete(IoStatusBlock, STATUS_SUCCESS, need);
    SignalEvent(Event);
    return STATUS_SUCCESS;
}

uint32_t KfpNtFlushBuffersFile(uint32_t FileHandle, XIO_STATUS_BLOCK* IoStatusBlock)
{
    if (auto* f = AsFile(FileHandle)) if (f->writable) f->stream.flush();
    Complete(IoStatusBlock, STATUS_SUCCESS, 0);
    return STATUS_SUCCESS;
}

uint32_t KfpNtDuplicateObject(uint32_t SourceHandle, be<uint32_t>* TargetHandle, uint32_t Options)
{
    if (auto* f = AsFile(SourceHandle)) f->refs++;
    else LOGF_WARNING("duplicating non-file handle 0x{:X} (shared, not refcounted)", SourceHandle);
    *TargetHandle = SourceHandle;
    return STATUS_SUCCESS;
}

uint32_t KfpNtClose(uint32_t handle)
{
    if (handle == GUEST_INVALID_HANDLE_VALUE || handle == 0) return STATUS_INVALID_HANDLE_;
    if (!IsKernelObject(handle))
    {
        LOGF_WARNING("close of unknown handle 0x{:X}", handle);
        return STATUS_INVALID_HANDLE_;
    }
    if (auto* f = AsFile(handle))
        if (--f->refs > 0) return STATUS_SUCCESS;
    if (auto* t = dynamic_cast<GuestThreadHandle*>(GetKernelObject(handle)))
        if (t->CloseWhileRunning()) return STATUS_SUCCESS;   // the thread frees its handle when it exits
    DestroyKernelObject(handle);
    return STATUS_SUCCESS;
}

uint32_t KfpFileOpenCount() { return g_fileOpens.load(); }

// Event signalling lives in imports.cpp (Event is defined there).
extern void KfpSignalEventHandle(uint32_t handle);
static void SignalEvent(uint32_t eventHandle)
{
    if (eventHandle) KfpSignalEventHandle(eventHandle);
}

GUEST_FUNCTION_HOOK(__imp__NtCreateFile, KfpNtCreateFile);
GUEST_FUNCTION_HOOK(__imp__NtOpenFile, KfpNtOpenFile);
GUEST_FUNCTION_HOOK(__imp__NtReadFile, KfpNtReadFile);
GUEST_FUNCTION_HOOK(__imp__NtReadFileScatter, KfpNtReadFileScatter);
GUEST_FUNCTION_HOOK(__imp__NtWriteFile, KfpNtWriteFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryInformationFile, KfpNtQueryInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtSetInformationFile, KfpNtSetInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryFullAttributesFile, KfpNtQueryFullAttributesFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryVolumeInformationFile, KfpNtQueryVolumeInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryDirectoryFile, KfpNtQueryDirectoryFile);
GUEST_FUNCTION_HOOK(__imp__NtFlushBuffersFile, KfpNtFlushBuffersFile);
GUEST_FUNCTION_HOOK(__imp__NtDuplicateObject, KfpNtDuplicateObject);
GUEST_FUNCTION_HOOK(__imp__NtClose, KfpNtClose);
