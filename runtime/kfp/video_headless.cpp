// Headless video (M2): Vd* kernel imports plus a "fake GPU" that consumes the game's
// PM4 command stream without drawing anything. It
//   * drains the ring buffer (write pointer = CP_RB_WPTR, written by the game through
//     the GPU's MMIO window at 0x7FC80000) and writes the read pointer back,
//   * follows indirect buffers,
//   * performs the memory writes the D3D runtime uses as fences (MEM_WRITE,
//     EVENT_WRITE_SHD, scratch-register write-back),
//   * raises command-buffer interrupts (PM4_INTERRUPT) and 60 Hz vblank interrupts
//     through the callback registered with VdSetGraphicsInterruptCallback,
//   * counts draws and swaps for the boot log.
// Packet formats follow the public Xenos/R500 PM4 documentation (and Xenia's notes).
// M3 replaces the "consume" part with a real Vulkan backend.
#include <stdafx.h>
#include <kernel/function.h>
#include <kernel/memory.h>
#include <cpu/guest_thread.h>

namespace
{
    constexpr uint32_t MMIO_BASE = 0x7FC80000;
    constexpr uint32_t REG_CP_RB_WPTR = 0x01C5;
    constexpr uint32_t REG_SCRATCH_UMSK = 0x01DC;
    constexpr uint32_t REG_SCRATCH_ADDR = 0x01DD;
    constexpr uint32_t REG_SCRATCH_REG0 = 0x0578;

    std::atomic<uint32_t> g_ringBase{ 0 }, g_ringDwords{ 0 }, g_rptrWriteBack{ 0 };
    std::atomic<uint32_t> g_irqCallback{ 0 }, g_irqUserData{ 0 };
    std::atomic<uint64_t> g_draws{ 0 }, g_packets{ 0 }, g_interrupts{ 0 }, g_vblanks{ 0 };
    std::atomic<uint64_t> g_swaps{ 0 };
    std::mutex g_irqMutex;
    uint32_t g_regs[0x10000];

    uint32_t ToVirtual(uint32_t addr)
    {
        // GPU addresses are physical; the physical heap lives at 0xA0000000.
        return addr < 0x20000000 ? addr + 0xA0000000 : addr;
    }

    uint32_t Read32(uint32_t guest) { return ByteSwap(*(uint32_t*)g_memory.Translate(guest)); }

    // GPU memory writes (MEM_WRITE, EVENT_WRITE_*): the GPU stores little-endian after the
    // endian swap encoded in the address's low bits; D3D uses mode 2 (8in32) so the CPU
    // reads the value as written.
    void GpuWrite(uint32_t addrWithEndian, uint32_t value)
    {
        uint32_t endian = addrWithEndian & 3;
        uint32_t addr = ToVirtual(addrWithEndian & ~3u);
        switch (endian)
        {
        case 0: break;
        case 1: value = ((value & 0x00FF00FF) << 8) | ((value >> 8) & 0x00FF00FF); break; // 8in16
        case 2: value = ByteSwap(value); break;                                           // 8in32
        case 3: value = (value << 16) | (value >> 16); break;                             // 16in32
        }
        *(uint32_t*)g_memory.Translate(addr) = value;
    }

    void RaiseInterrupt(uint32_t source)
    {
        uint32_t cb = g_irqCallback;
        if (!cb) return;
        if (source == 1)
        {
            uint32_t rec = Read32(g_irqUserData + 10900);
            LOGF("irq 1: record 0x{:08X} -> cb 0x{:08X} arg 0x{:08X}", rec, rec ? Read32(rec + 16) : 0, rec ? Read32(rec + 20) : 0);
        }
        static thread_local GuestThreadContext* ctx = nullptr;
        if (!ctx) ctx = new GuestThreadContext(0);
        std::lock_guard lock(g_irqMutex);
        ctx->ppcContext.r3.u64 = source;
        ctx->ppcContext.r4.u64 = g_irqUserData;
        g_memory.FindFunction(cb)(ctx->ppcContext, g_memory.base);
    }

    void WriteRegister(uint32_t reg, uint32_t value)
    {
        reg &= 0xFFFF;
        g_regs[reg] = value;
        *(uint32_t*)g_memory.Translate(MMIO_BASE + reg * 4) = ByteSwap(value);

        if (reg >= REG_SCRATCH_REG0 && reg < REG_SCRATCH_REG0 + 8)
        {
            uint32_t i = reg - REG_SCRATCH_REG0;
            if (g_regs[REG_SCRATCH_UMSK] & (1u << i))
            {
                // scratch write-back is always big-endian (D3D's interrupt mailbox lives here)
                uint32_t addr = ToVirtual((g_regs[REG_SCRATCH_ADDR] & ~3u) + i * 4);
                *(uint32_t*)g_memory.Translate(addr) = ByteSwap(value);
            }
        }
    }

    struct Reader
    {
        uint32_t base, dwords, pos;   // pos in dwords; a ring wraps, an indirect buffer doesn't
        bool ring;
        uint32_t Next()
        {
            uint32_t v = Read32(base + (pos % (ring ? dwords : 0xFFFFFFFF)) * 4);
            pos++;
            return v;
        }
    };

    void Execute(Reader& r, uint32_t endPos, int depth);

    bool Trace()
    {
        static const bool on = getenv("KFP_PM4_TRACE") != nullptr;
        return on && g_packets < 4000;
    }

    void ExecutePacket(Reader& r, int depth)
    {
        uint32_t at = r.base + (r.pos % (r.ring ? r.dwords : 0xFFFFFFFF)) * 4;
        uint32_t h = r.Next();
        g_packets++;
        if (Trace())
        {
            std::string args;
            uint32_t n = (h >> 30) == 3 || (h >> 30) == 0 ? std::min<uint32_t>(((h >> 16) & 0x3FFF) + 1, 6) : 0;
            for (uint32_t i = 0; i < n; i++) args += fmt::format(" {:08X}", Read32(r.base + ((r.pos + i) % (r.ring ? r.dwords : 0xFFFFFFFF)) * 4));
            LOGF("pm4 d{} @{:08X} {:08X} type{} op 0x{:02X}:{}", depth, at, h, h >> 30, (h >> 8) & 0x7F, args);
        }
        switch (h >> 30)
        {
        case 0:   // register writes
        {
            uint32_t count = ((h >> 16) & 0x3FFF) + 1, reg = h & 0x7FFF;
            bool oneReg = (h >> 15) & 1;
            for (uint32_t i = 0; i < count; i++)
                WriteRegister(oneReg ? reg : reg + i, r.Next());
            return;
        }
        case 1:   // two register writes
        {
            uint32_t a = r.Next(), b = r.Next();
            WriteRegister(h & 0x7FF, a);
            WriteRegister((h >> 11) & 0x7FF, b);
            return;
        }
        case 2:   // filler
            return;
        }

        uint32_t op = (h >> 8) & 0x7F, count = ((h >> 16) & 0x3FFF) + 1;
        uint32_t start = r.pos;
        switch (op)
        {
        case 0x3F:   // INDIRECT_BUFFER
        case 0x37:   // INDIRECT_BUFFER_PFD
        {
            uint32_t addr = ToVirtual(r.Next() & ~3u), size = r.Next() & 0xFFFFF;
            if (depth < 4)
            {
                Reader ib{ addr, size, 0, false };
                Execute(ib, size, depth + 1);
            }
            break;
        }
        case 0x3D:   // MEM_WRITE: address, values...
        {
            uint32_t addr = r.Next();
            for (uint32_t i = 1; i < count; i++)
                GpuWrite(addr + (i - 1) * 4, r.Next());
            break;
        }
        case 0x58:   // EVENT_WRITE_SHD: initiator, address, value
        {
            uint32_t initiator = r.Next(), addr = r.Next(), value = r.Next();
            GpuWrite(addr, (initiator >> 31) ? (uint32_t)g_swaps.load() : value);
            break;
        }
        case 0x59:   // EVENT_WRITE_EXT: initiator, address, extents -> writes 6 shorts of zero-ish
        {
            r.Next(); uint32_t addr = r.Next();
            for (int i = 0; i < 3; i++) GpuWrite(addr + i * 4, 0);
            break;
        }
        case 0x45:   // COND_WRITE: poll info, poll addr/reg, reference, mask, write addr/reg, value
        {
            uint32_t info = r.Next(); r.Next(); r.Next(); r.Next();
            uint32_t waddr = r.Next(), value = r.Next();
            if (info & 0x100) GpuWrite(waddr, value); else WriteRegister(waddr, value);   // condition assumed true
            break;
        }
        case 0x54:   // INTERRUPT: cpu mask
            g_interrupts++;
            RaiseInterrupt(1);
            break;
        case 0x22:   // DRAW_INDX
        case 0x36:   // DRAW_INDX_2
            g_draws++;
            break;
        case 0x2D:   // SET_CONSTANT: offset type, values
        {
            uint32_t offsetType = r.Next(), index = offsetType & 0x7FF, type = (offsetType >> 16) & 0xFF;
            static constexpr uint32_t BASES[] = { 0x4000, 0x4800, 0x4900, 0x4908, 0x2000 };   // ALU, FETCH, BOOL, LOOP, REGISTERS
            uint32_t base = type < 5 ? BASES[type] : 0x2000;
            for (uint32_t i = 1; i < count; i++)
                WriteRegister(base + index + i - 1, r.Next());
            break;
        }
        case 0x64:   // XE_SWAP (some XDKs emit a private swap packet)
            g_swaps++;
            break;
        default:     // ME_INIT, NOP, WAIT_REG_MEM, REG_RMW, IM_LOAD*, LOAD_ALU_CONSTANT, ...: nothing to do headless
            break;
        }
        r.pos = start + count;   // always skip the full payload
    }

    void Execute(Reader& r, uint32_t endPos, int depth)
    {
        while (r.pos != endPos)
        {
            ExecutePacket(r, depth);
            if (!r.ring && r.pos > endPos) break;
        }
    }

    void GpuThread()
    {
        uint32_t rptr = 0;
        while (true)
        {
            uint32_t wptr = Read32(MMIO_BASE + REG_CP_RB_WPTR * 4);
            uint32_t dwords = g_ringDwords;
            if (dwords && wptr != rptr)
            {
                Reader ring{ g_ringBase, dwords, rptr, true };
                // Packets never straddle wptr; normalise positions into one lap.
                uint32_t end = wptr >= rptr ? wptr : wptr + dwords;
                while (ring.pos < end)
                    ExecutePacket(ring, 0);
                rptr = ring.pos % dwords;
                if (uint32_t wb = g_rptrWriteBack)
                    *(uint32_t*)g_memory.Translate(ToVirtual(wb)) = ByteSwap(rptr);
            }
            else
                std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    void VblankThread()
    {
        auto next = std::chrono::steady_clock::now();
        while (true)
        {
            next += std::chrono::microseconds(16667);
            std::this_thread::sleep_until(next);
            g_vblanks++;
            RaiseInterrupt(0);
        }
    }

    std::once_flag g_startGpu;
    void StartGpu()
    {
        std::call_once(g_startGpu, [] {
            std::thread(GpuThread).detach();
            std::thread(VblankThread).detach();
        });
    }
}

void KfpCountVdSwap();

std::string KfpGpuStats()
{
    return fmt::format("packets {} draws {} irq {} vblank {}", g_packets.load(), g_draws.load(), g_interrupts.load(), g_vblanks.load());
}

void VdQueryVideoMode(XVIDEO_MODE* vm)
{
    memset(vm, 0, sizeof(XVIDEO_MODE));
    vm->DisplayWidth = 1280;
    vm->DisplayHeight = 720;
    vm->IsInterlaced = false;
    vm->IsWidescreen = true;
    vm->IsHighDefinition = true;
    vm->RefreshRate = 0x42700000;   // 60.0f
    vm->VideoStandard = 1;          // NTSC
    vm->Unknown4A = 0x4A;
    vm->Unknown01 = 0x01;
}

uint32_t VdQueryVideoFlags() { return 0x7; }   // widescreen | HD | 1280 wide

void VdGetCurrentDisplayInformation(uint8_t* info)
{
    memset(info, 0, 0x58);
    *(be<uint16_t>*)(info + 0x00) = 1280;   // front buffer width
    *(be<uint16_t>*)(info + 0x02) = 720;    // front buffer height
    *(be<uint16_t>*)(info + 0x10) = 1280;   // display width
    *(be<uint16_t>*)(info + 0x12) = 720;    // display height
    *(be<uint32_t>*)(info + 0x48) = 60;     // refresh rate
}

void VdGetCurrentDisplayGamma(be<uint32_t>* type, be<float>* power)
{
    *type = 1;
    *power = 2.22222233f;
}

void VdInitializeRingBuffer(uint32_t base, uint32_t sizeLog2)
{
    g_ringBase = ToVirtual(base);
    g_ringDwords = (1u << (sizeLog2 + 3)) / 4;
    LOGF("ring buffer 0x{:08X}, {} dwords", g_ringBase.load(), g_ringDwords.load());
    StartGpu();
}

void VdEnableRingBufferRPtrWriteBack(uint32_t addr, uint32_t blockLog2)
{
    g_rptrWriteBack = addr;
    LOGF("rptr write-back 0x{:08X}", addr);
}

void VdSetGraphicsInterruptCallback(uint32_t callback, uint32_t userData)
{
    g_irqCallback = callback;
    g_irqUserData = userData;
    LOGF("graphics interrupt callback 0x{:08X} (0x{:X})", callback, userData);
}

void VdGetSystemCommandBuffer(be<uint32_t>* p0, be<uint32_t>* p1)
{
    *p0 = 0xBEEF0000;
    *p1 = 0xBEEF0001;
}

uint32_t VdSwap(uint32_t bufferPtr, uint32_t fetchPtr, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)
{
    // The real kernel writes a small PM4 packet at bufferPtr (the space D3D reserved);
    // leave it as NOPs so the ring stays well-formed.
    if (bufferPtr)
    {
        auto* p = (be<uint32_t>*)g_memory.Translate(bufferPtr);
        for (int i = 0; i < 64; i++) p[i] = 0x80000000;   // type-2 filler
    }
    g_swaps++;
    KfpCountVdSwap();
    return 0;
}

uint32_t VdReturnZero() { return 0; }
uint32_t VdReturnOne() { return 1; }

void VdPersistDisplay(uint32_t, be<uint32_t>* unk)
{
    if (unk) *unk = 0;
}

GUEST_FUNCTION_HOOK(__imp__VdQueryVideoMode, VdQueryVideoMode);
GUEST_FUNCTION_HOOK(__imp__XGetVideoMode, VdQueryVideoMode);
GUEST_FUNCTION_HOOK(__imp__VdQueryVideoFlags, VdQueryVideoFlags);
GUEST_FUNCTION_HOOK(__imp__VdGetCurrentDisplayInformation, VdGetCurrentDisplayInformation);
GUEST_FUNCTION_HOOK(__imp__VdGetCurrentDisplayGamma, VdGetCurrentDisplayGamma);
GUEST_FUNCTION_HOOK(__imp__VdInitializeRingBuffer, VdInitializeRingBuffer);
GUEST_FUNCTION_HOOK(__imp__VdEnableRingBufferRPtrWriteBack, VdEnableRingBufferRPtrWriteBack);
GUEST_FUNCTION_HOOK(__imp__VdSetGraphicsInterruptCallback, VdSetGraphicsInterruptCallback);
GUEST_FUNCTION_HOOK(__imp__VdGetSystemCommandBuffer, VdGetSystemCommandBuffer);
GUEST_FUNCTION_HOOK(__imp__VdSwap, VdSwap);
GUEST_FUNCTION_HOOK(__imp__VdPersistDisplay, VdPersistDisplay);
GUEST_FUNCTION_HOOK(__imp__VdInitializeEngines, VdReturnOne);
GUEST_FUNCTION_HOOK(__imp__VdIsHSIOTrainingSucceeded, VdReturnOne);
GUEST_FUNCTION_HOOK(__imp__VdShutdownEngines, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdSetDisplayMode, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdCallGraphicsNotificationRoutines, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdInitializeScalerCommandBuffer, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdRetrainEDRAM, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdRetrainEDRAMWorker, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdEnableDisableClockGating, VdReturnZero);
GUEST_FUNCTION_HOOK(__imp__VdSetSystemCommandBufferGpuIdentifierAddress, VdReturnZero);
