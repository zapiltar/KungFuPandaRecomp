// NtAllocateVirtualMemory / NtFreeVirtualMemory / NtQueryVirtualMemory for KFP.
// The whole 4 GB guest space is already committed host memory, so this only tracks
// which guest ranges are reserved. Game allocations live in 0x40000000-0x7FFF0000
// (the runtime's own heap is below 0x40000000, physical memory at 0xA0000000+).
#include <stdafx.h>
#include <kernel/function.h>
#include <kernel/memory.h>
#include <kernel/heap.h>
#include <kernel/xdm.h>
#include <map>

namespace
{
    constexpr uint32_t VA_BEGIN = 0x40000000;
    constexpr uint32_t VA_END   = 0x7FFF0000;
    constexpr uint32_t PAGE_4K  = 0x1000;
    constexpr uint32_t PAGE_64K = 0x10000;

    constexpr uint32_t MEM_COMMIT_ = 0x1000, MEM_RESERVE_ = 0x2000, MEM_DECOMMIT_ = 0x4000, MEM_RELEASE_ = 0x8000;
    constexpr uint32_t MEM_FREE_ = 0x10000, MEM_PRIVATE_ = 0x20000, MEM_LARGE_PAGES_ = 0x20000000;
    constexpr uint32_t MEM_TOP_DOWN_ = 0x100000;

    constexpr uint32_t STATUS_NO_MEMORY_ = 0xC0000017;
    constexpr uint32_t STATUS_CONFLICTING_ADDRESSES_ = 0xC0000018;
    constexpr uint32_t STATUS_MEMORY_NOT_ALLOCATED_ = 0xC00000A0;
    constexpr uint32_t STATUS_INVALID_PARAMETER_ = 0xC000000D;

    struct Region { uint32_t size; uint32_t protect; bool committed; };
    std::mutex g_vaMutex;
    std::map<uint32_t, Region> g_regions;   // base -> region
    uint64_t g_vaInUse = 0;

    // Region containing addr, if any.
    std::map<uint32_t, Region>::iterator Find(uint32_t addr)
    {
        auto it = g_regions.upper_bound(addr);
        if (it == g_regions.begin()) return g_regions.end();
        --it;
        return (addr < it->first + it->second.size) ? it : g_regions.end();
    }

    bool RangeFree(uint32_t base, uint32_t size)
    {
        auto it = g_regions.lower_bound(base);
        if (it != g_regions.end() && it->first < base + size) return false;
        if (it != g_regions.begin())
        {
            --it;
            if (it->first + it->second.size > base) return false;
        }
        return true;
    }

    uint32_t FindFree(uint32_t size, uint32_t align, bool topDown)
    {
        if (!topDown)
        {
            uint32_t cand = VA_BEGIN;
            for (auto& [b, r] : g_regions)
            {
                if (b >= cand + size && cand + size <= VA_END) return cand;
                cand = std::max(cand, (b + r.size + align - 1) & ~(align - 1));
            }
            return (uint64_t)cand + size <= VA_END ? cand : 0;
        }
        uint32_t cand = (VA_END - size) & ~(align - 1);
        for (auto it = g_regions.rbegin(); it != g_regions.rend(); ++it)
        {
            if (it->first + it->second.size <= cand) return cand >= VA_BEGIN ? cand : 0;
            if (it->first < size) return 0;
            cand = (it->first - size) & ~(align - 1);
        }
        return cand >= VA_BEGIN ? cand : 0;
    }
}

uint32_t KfpNtAllocateVirtualMemory(be<uint32_t>* BaseAddress, be<uint32_t>* RegionSize, uint32_t AllocationType,
                                    uint32_t Protect, uint32_t DebugMemory)
{
    uint32_t align = (AllocationType & MEM_LARGE_PAGES_) ? PAGE_64K : PAGE_4K;
    uint32_t size = (RegionSize->get() + align - 1) & ~(align - 1);
    uint32_t base = BaseAddress->get() & ~(align - 1);
    if (size == 0) return STATUS_INVALID_PARAMETER_;

    std::lock_guard lock(g_vaMutex);

    if (base != 0)
    {
        auto it = Find(base);
        if (it != g_regions.end())
        {
            // Committing inside an existing reservation.
            if (base + size > it->first + it->second.size) return STATUS_CONFLICTING_ADDRESSES_;
            if (AllocationType & MEM_COMMIT_) it->second.committed = true;
            *BaseAddress = base;
            *RegionSize = size;
            return STATUS_SUCCESS;
        }
        if (base < VA_BEGIN || base + size > VA_END || !RangeFree(base, size))
        {
            LOGF_WARNING("requested 0x{:X}+0x{:X} unavailable", base, size);
            return STATUS_CONFLICTING_ADDRESSES_;
        }
    }
    else
    {
        // 64 KB alignment for reservations, like the real kernel.
        base = FindFree(size, PAGE_64K, AllocationType & MEM_TOP_DOWN_);
        if (!base)
        {
            LOGF_ERROR("out of guest VA for 0x{:X} bytes (in use 0x{:X})", size, g_vaInUse);
            return STATUS_NO_MEMORY_;
        }
    }

    g_regions[base] = { size, Protect, (AllocationType & MEM_COMMIT_) != 0 };
    g_vaInUse += size;
    memset(g_memory.Translate(base), 0, size);
    *BaseAddress = base;
    *RegionSize = size;
    LOGF("0x{:08X}+0x{:X} type 0x{:X} prot 0x{:X}", base, size, AllocationType, Protect);
    return STATUS_SUCCESS;
}

uint32_t KfpNtFreeVirtualMemory(be<uint32_t>* BaseAddress, be<uint32_t>* RegionSize, uint32_t FreeType, uint32_t DebugMemory)
{
    std::lock_guard lock(g_vaMutex);
    uint32_t base = BaseAddress->get();
    auto it = Find(base);
    if (it == g_regions.end())
    {
        LOGF_WARNING("free of unallocated 0x{:X}", base);
        return STATUS_MEMORY_NOT_ALLOCATED_;
    }
    if (FreeType & MEM_RELEASE_)
    {
        *BaseAddress = it->first;
        *RegionSize = it->second.size;
        g_vaInUse -= it->second.size;
        g_regions.erase(it);
        return STATUS_SUCCESS;
    }
    // MEM_DECOMMIT: zero the range, keep the reservation.
    uint32_t size = RegionSize->get() ? RegionSize->get() : it->second.size - (base - it->first);
    memset(g_memory.Translate(base), 0, size);
    *RegionSize = size;
    return STATUS_SUCCESS;
}

struct X_MEMORY_BASIC_INFORMATION
{
    be<uint32_t> BaseAddress, AllocationBase, AllocationProtect, RegionSize, State, Protect, Type;
};

uint32_t KfpNtQueryVirtualMemory(uint32_t BaseAddress, X_MEMORY_BASIC_INFORMATION* Info, uint32_t InfoLength)
{
    std::lock_guard lock(g_vaMutex);
    auto it = Find(BaseAddress);
    if (it == g_regions.end())
    {
        Info->BaseAddress = BaseAddress & ~(PAGE_4K - 1);
        Info->AllocationBase = 0;
        Info->AllocationProtect = 0;
        Info->RegionSize = PAGE_4K;
        Info->State = MEM_FREE_;
        Info->Protect = 1; // PAGE_NOACCESS
        Info->Type = 0;
        return STATUS_SUCCESS;
    }
    Info->BaseAddress = BaseAddress & ~(PAGE_4K - 1);
    Info->AllocationBase = it->first;
    Info->AllocationProtect = it->second.protect;
    Info->RegionSize = it->first + it->second.size - (BaseAddress & ~(PAGE_4K - 1));
    Info->State = it->second.committed ? MEM_COMMIT_ : MEM_RESERVE_;
    Info->Protect = it->second.protect;
    Info->Type = MEM_PRIVATE_;
    return STATUS_SUCCESS;
}

uint32_t KfpMmQueryAllocationSize(uint32_t address)
{
    {
        std::lock_guard lock(g_vaMutex);
        auto it = Find(address);
        if (it != g_regions.end()) return it->second.size;
    }
    return (uint32_t)g_userHeap.Size(g_memory.Translate(address));
}

GUEST_FUNCTION_HOOK(__imp__NtAllocateVirtualMemory, KfpNtAllocateVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__NtFreeVirtualMemory, KfpNtFreeVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__NtQueryVirtualMemory, KfpNtQueryVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__MmQueryAllocationSize, KfpMmQueryAllocationSize);
