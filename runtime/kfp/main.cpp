// Kung Fu Panda Recompiled: loader and headless entry point (M2).
//
//   kfp_headless [--game <extracted disc dir>] [--image <decrypted image>] [--xex <default.xex>]
//                [--seconds N] [--log <file>]
//
// The decrypted image comes from `xexscan default.xex --dump`. XenonUtils leaves the
// import records in a known state there: thunks are `nop..blr` (0x60000000 big-endian)
// and every other record holds its ordinal byte-swapped. We point IAT slots at their
// thunks (the function table maps thunk -> host import) and kernel variables at
// runtime-owned memory.
#include <stdafx.h>
#include <kernel/memory.h>
#include <kernel/heap.h>
#include <kernel/function.h>
#include <cpu/guest_thread.h>
#include <user/paths.h>
#include "kernel_io.h"
#include <cpu/ppc_context.h>

Memory g_memory;
Heap g_userHeap;

namespace fs = std::filesystem;

namespace
{
    constexpr uint32_t IMAGE_BASE = 0x82000000;

    struct Vars
    {
        uint32_t timeStampBundle = 0;   // KeTimeStampBundle
        uint32_t moduleEntry = 0;       // LDR_DATA_TABLE_ENTRY-ish
        uint32_t xexHeader = 0;         // guest copy of the XEX header
    } g_vars;

    std::atomic<bool> g_running{ true };
    std::atomic<uint64_t> g_vdSwaps{ 0 };

    std::vector<uint8_t> ReadAll(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    uint32_t BE32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
    uint16_t BE16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

    uint32_t AllocZeroed(uint32_t size, uint32_t align = 0x10)
    {
        void* p = g_userHeap.AllocPhysical(size, align);
        memset(p, 0, size);
        return g_memory.MapVirtual(p);
    }

    void Store32(uint32_t guest, uint32_t value) { *(be<uint32_t>*)g_memory.Translate(guest) = value; }

    // Kernel variable storage, by ordinal (xboxkrnl.exe).
    uint32_t KernelVariable(uint32_t ordinal, const std::vector<uint8_t>& xex)
    {
        switch (ordinal)
        {
        case 0x1B: return AllocZeroed(0x40);                           // ExThreadObjectType
        case 0x59: return AllocZeroed(0x100);                          // KeDebugMonitorData
        case 0x266: return AllocZeroed(0x100);                         // KeCertMonitorData
        case 0x1BE: return AllocZeroed(0x10);                          // VdGlobalDevice
        case 0x1C1: return AllocZeroed(0x20);                          // VdHSIOCalibrationLock (critical section)
        case 0x1C0: { uint32_t a = AllocZeroed(4); Store32(a, 500); return a; }   // VdGpuClockInMHz
        case 0x158:                                                     // XboxKrnlVersion
        {
            uint32_t a = AllocZeroed(8);
            auto* v = (be<uint16_t>*)g_memory.Translate(a);
            v[0] = 2; v[1] = 0; v[2] = 17559; v[3] = 0;                 // a late retail kernel
            return a;
        }
        case 0xAD: return g_vars.timeStampBundle;                      // KeTimeStampBundle
        case 0x1AE:                                                     // ExLoadedCommandLine
        {
            const char cmd[] = "\"default.xex\"";
            uint32_t a = AllocZeroed(0x100);
            memcpy(g_memory.Translate(a), cmd, sizeof(cmd));
            return a;
        }
        case 0x193:                                                     // XexExecutableModuleHandle
        {
            uint32_t a = AllocZeroed(4);
            Store32(a, g_vars.moduleEntry);
            return a;
        }
        default:
            LOGF_WARNING("unknown kernel variable ordinal 0x{:X}", ordinal);
            return AllocZeroed(0x100);
        }
    }

    bool LoadImage(const fs::path& imagePath, const fs::path& xexPath, uint32_t& entry)
    {
        auto image = ReadAll(imagePath);
        auto xex = ReadAll(xexPath);
        if (image.empty() || xex.size() < 0x18 || memcmp(xex.data(), "XEX2", 4) != 0)
        {
            LOGF_ERROR("cannot read image {} / xex {}", imagePath.string(), xexPath.string());
            return false;
        }
        memcpy(g_memory.Translate(IMAGE_BASE), image.data(), image.size());
        LOGF("image: 0x{:X} bytes at 0x{:08X}", image.size(), IMAGE_BASE);

        // Guest copy of the XEX header + a module entry pointing at it (+0x58).
        uint32_t headerSize = BE32(&xex[8]);
        g_vars.xexHeader = AllocZeroed(headerSize, 0x1000);
        memcpy(g_memory.Translate(g_vars.xexHeader), xex.data(), headerSize);
        g_vars.moduleEntry = AllocZeroed(0x100);
        Store32(g_vars.moduleEntry + 0x18, IMAGE_BASE);                // DllBase
        Store32(g_vars.moduleEntry + 0x58, g_vars.xexHeader);          // XexHeaderBase
        g_vars.timeStampBundle = AllocZeroed(0x18);

        // Optional headers: entry point and import libraries.
        uint32_t nhdr = BE32(&xex[0x14]);
        uint32_t imports = 0;
        entry = 0;
        for (uint32_t i = 0; i < nhdr; i++)
        {
            uint32_t key = BE32(&xex[0x18 + i * 8]), val = BE32(&xex[0x18 + i * 8 + 4]);
            if (key == 0x00010100) entry = val;
            if (key == 0x000103FF) imports = val;
        }

        uint32_t thunks = 0, iat = 0, vars = 0;
        if (imports)
        {
            uint32_t strSize = BE32(&xex[imports + 4]), nLibs = BE32(&xex[imports + 8]);
            std::vector<std::string> names;
            for (uint32_t p = imports + 12, i = 0; i < nLibs; i++)
            {
                names.emplace_back((const char*)&xex[p]);
                p += (uint32_t)((names.back().size() + 4) & ~3u);
            }
            uint32_t lib = imports + 12 + strSize;
            for (uint32_t l = 0; l < nLibs; l++)
            {
                uint32_t libSize = BE32(&xex[lib]);
                uint16_t nameIndex = BE16(&xex[lib + 0x24]), count = BE16(&xex[lib + 0x26]);
                bool kernel = names[nameIndex] == "xboxkrnl.exe";
                auto isThunk = [&](uint32_t addr) { return BE32((uint8_t*)g_memory.Translate(addr)) == 0x60000000; };
                for (uint32_t r = 0; r < count; r++)
                {
                    uint32_t rec = BE32(&xex[lib + 0x28 + r * 4]);
                    if (isThunk(rec)) { thunks++; continue; }
                    uint32_t ordinal = *(uint32_t*)g_memory.Translate(rec) & 0xFFFF;   // byte-swapped by XenonUtils
                    uint32_t next = r + 1 < count ? BE32(&xex[lib + 0x28 + (r + 1) * 4]) : 0;
                    if (next && isThunk(next))
                    {
                        Store32(rec, next);   // IAT slot -> thunk; calls through it reach the host import
                        iat++;
                    }
                    else
                    {
                        if (!kernel) LOGF_WARNING("{} variable ordinal 0x{:X} not supported", names[nameIndex], ordinal);
                        Store32(rec, KernelVariable(ordinal, xex));
                        vars++;
                    }
                }
                lib += libSize;
            }
        }
        LOGF("imports: {} thunks, {} IAT slots, {} variables; entry 0x{:08X}", thunks, iat, vars, entry);
        return entry != 0;
    }

    void TimeStampThread()
    {
        using namespace std::chrono;
        auto start = steady_clock::now();
        while (g_running)
        {
            auto ms = duration_cast<milliseconds>(steady_clock::now() - start).count();
            auto* b = (be<uint64_t>*)g_memory.Translate(g_vars.timeStampBundle);
            uint64_t ft = duration_cast<duration<int64_t, std::ratio<1, 10000000>>>(system_clock::now().time_since_epoch()).count() + 116444736000000000ull;
            b[0] = (uint64_t)ms * 10000;   // InterruptTime (100 ns)
            b[1] = ft;                     // SystemTime
            *(be<uint32_t>*)(b + 2) = (uint32_t)ms;   // TickCount (ms)
            std::this_thread::sleep_for(milliseconds(1));
        }
    }
}

// RtlImageXexHeaderField(xexHeaderBase, key): inline values for (key & 0xFF) <= 1,
// otherwise the guest address of the field data.
uint32_t KfpRtlImageXexHeaderField(uint32_t headerBase, uint32_t key)
{
    auto* h = (uint8_t*)g_memory.Translate(headerBase);
    uint32_t n = BE32(h + 0x14);
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t k = BE32(h + 0x18 + i * 8), v = BE32(h + 0x18 + i * 8 + 4);
        if (k == key)
            return (key & 0xFF) <= 1 ? v : headerBase + v;
    }
    return 0;
}
GUEST_FUNCTION_HOOK(__imp__RtlImageXexHeaderField, KfpRtlImageXexHeaderField);

#ifdef _WIN32
// Crash report: host RIP as an offset into the exe (resolve with tools/symbolize.sh) plus
// the guest view (faulting guest address, guest LR/SP of this thread).
static LONG CALLBACK KfpCrashHandler(EXCEPTION_POINTERS* e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW && code != 0xC0000409)
        return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t rip = (uintptr_t)e->ExceptionRecord->ExceptionAddress;
    uintptr_t exe = (uintptr_t)GetModuleHandleW(nullptr);
    uintptr_t fault = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    auto base = (uintptr_t)g_memory.base;
    PPCContext* ctx = GetPPCContext();
    LOGF_ERROR("CRASH code 0x{:08X} at exe+0x{:X} (thread {}) fault 0x{:X}{}",
        code, rip - exe, GetCurrentThreadId(), fault,
        fault >= base && fault < base + 0x100000000ull ? fmt::format(" = guest 0x{:08X}", fault - base) : std::string());
    if (ctx)
        LOGF_ERROR("guest lr 0x{:08X} ctr 0x{:08X} sp 0x{:08X} r3 0x{:08X} r4 0x{:08X} r31 0x{:08X}",
            (uint32_t)ctx->lr, ctx->ctr.u32, ctx->r1.u32, ctx->r3.u32, ctx->r4.u32, ctx->r31.u32);
    if (kfp::log::File()) std::fflush(kfp::log::File());
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

uint32_t KfpFileOpenCount();
uint64_t KfpAudioFramesSubmitted();
std::string KfpGpuStats();
void KfpCountVdSwap() { g_vdSwaps++; }

int main(int argc, char** argv)
{
    fs::path root = fs::current_path();
    fs::path game = root / "game", image, xex, logPath = root / "build" / "kfp_headless.log";
    int seconds = 30;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string a = argv[i];
        if (a == "--game") game = argv[i + 1];
        else if (a == "--image") image = argv[i + 1];
        else if (a == "--xex") xex = argv[i + 1];
        else if (a == "--seconds") seconds = std::atoi(argv[i + 1]);
        else if (a == "--log") logPath = argv[i + 1];
    }
    if (image.empty()) image = game / "default.image.bin";
    if (xex.empty()) xex = game / "default.xex";

    kfp::log::File() = std::fopen(logPath.string().c_str(), "w");
#ifdef _WIN32
    AddVectoredExceptionHandler(1, KfpCrashHandler);
#endif
    if (!g_memory.base)
    {
        LOG_ERROR("could not reserve 4 GB of guest address space");
        return 1;
    }
    g_userHeap.Init();

    GamePathStorage() = game;
    UserPathStorage() = game.parent_path() / "user";
    KfpIndexDisc(game);

    uint32_t entry = 0;
    if (!LoadImage(image, xex, entry))
        return 1;

    std::thread(TimeStampThread).detach();

    // Watchdog/heartbeat: shows whether the game reaches a frame loop.
    std::thread([seconds] {
        for (int s = 1; s <= seconds; s++)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            LOGF("t={}s files opened {} | VdSwap {} | audio frames {} | gpu {}", s, KfpFileOpenCount(), g_vdSwaps.load(), KfpAudioFramesSubmitted(), KfpGpuStats());
        }
        LOG("time limit reached, thread dump:");
        KfpDumpThreads();
        if (kfp::log::File()) std::fflush(kfp::log::File());
        std::_Exit(0);
    }).detach();

    LOGF("starting guest at 0x{:08X}", entry);
    GuestThread::Start({ entry, 0, 0 });
    LOG("guest entry returned");
    if (kfp::log::File()) std::fflush(kfp::log::File());
    return 0;
}
