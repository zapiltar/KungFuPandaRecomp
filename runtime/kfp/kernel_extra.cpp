// Imports Kung Fu Panda needs that UnleashedRecomp does not provide.
#include <stdafx.h>
#include <kernel/function.h>
#include <kernel/memory.h>
#include <kernel/heap.h>

// One signed-in offline profile on pad 0.
uint32_t KfpXamUserGetXUID(uint32_t userIndex, uint32_t type, be<uint64_t>* xuid)
{
    if (userIndex != 0) return 0x80070525; // ERROR_NO_SUCH_USER as HRESULT
    *xuid = 0xE000004B46500001ull;          // offline XUID ("KFP")
    return 0;
}
GUEST_FUNCTION_HOOK(__imp__XamUserGetXUID, KfpXamUserGetXUID);

// XMA hardware-context API. Audio is M5: for now every context is idle, input buffers
// are reported consumed and output is empty, which keeps the game's audio thread
// from blocking. Calls are logged once each so we can see what the game drives.
#define KFP_XMA_STUB(name, ret)                                   \
    uint32_t Kfp##name(uint32_t a, uint32_t b)                    \
    {                                                             \
        static std::once_flag once;                               \
        std::call_once(once, [] { LOG_UTILITY(#name); });         \
        return ret;                                               \
    }                                                             \
    GUEST_FUNCTION_HOOK(__imp__##name, Kfp##name);

KFP_XMA_STUB(XMAInitializeContext, 0)
KFP_XMA_STUB(XMAEnableContext, 0)
KFP_XMA_STUB(XMADisableContext, 0)
KFP_XMA_STUB(XMAGetInputBufferReadOffset, 0)
KFP_XMA_STUB(XMASetInputBufferReadOffset, 0)
KFP_XMA_STUB(XMAGetOutputBufferReadOffset, 0)
KFP_XMA_STUB(XMASetOutputBufferReadOffset, 0)
KFP_XMA_STUB(XMAGetOutputBufferWriteOffset, 0)
KFP_XMA_STUB(XMAIsInputBuffer0Valid, 0)
KFP_XMA_STUB(XMAIsInputBuffer1Valid, 0)
KFP_XMA_STUB(XMASetInputBuffer0Valid, 0)
KFP_XMA_STUB(XMASetInputBuffer1Valid, 0)
KFP_XMA_STUB(XMAIsOutputBufferValid, 0)
KFP_XMA_STUB(XMASetOutputBufferValid, 0)

// XMA contexts: real guest memory so the game can poke the register block.
uint32_t KfpXMACreateContext(be<uint32_t>* context)
{
    void* p = g_userHeap.AllocPhysical(0x40, 0x100);
    memset(p, 0, 0x40);
    *context = g_memory.MapVirtual(p);
    return 0;
}
uint32_t KfpXMAReleaseContext(uint32_t context)
{
    if (context) g_userHeap.Free(g_memory.Translate(context));
    return 0;
}
GUEST_FUNCTION_HOOK(__imp__XMACreateContext, KfpXMACreateContext);
GUEST_FUNCTION_HOOK(__imp__XMAReleaseContext, KfpXMAReleaseContext);
