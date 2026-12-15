// Null audio driver (M2): runs the game's XAudio render-driver callback at the
// hardware rate (256 samples @ 48 kHz) and throws the mixed frames away.
// Modelled on UnleashedRecomp's apu/audio.cpp + sdl2_driver.cpp (GPL-3.0).
#include <stdafx.h>
#include <apu/audio.h>
#include <cpu/guest_thread.h>
#include <kernel/memory.h>
#include <kernel/heap.h>

#define AUDIO_DRIVER_KEY (uint32_t)('DAUD')

static PPCFunc* g_clientCallback;
static uint32_t g_clientCallbackParam;
static std::atomic<uint64_t> g_framesSubmitted;

static void AudioThread()
{
    GuestThreadContext ctx(0);
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::nanoseconds(1'000'000'000ull * XAUDIO_NUM_SAMPLES / XAUDIO_SAMPLES_HZ);
    auto next = clock::now();
    while (true)
    {
        ctx.ppcContext.r3.u32 = g_clientCallbackParam;
        g_clientCallback(ctx.ppcContext, g_memory.base);
        next += period;
        std::this_thread::sleep_until(next);
    }
}

void XAudioInitializeSystem() {}

void XAudioRegisterClient(PPCFunc* callback, uint32_t param)
{
    auto* pClientParam = static_cast<uint32_t*>(g_userHeap.Alloc(sizeof(param)));
    *pClientParam = ByteSwap(param);
    g_clientCallbackParam = g_memory.MapVirtual(pClientParam);
    g_clientCallback = callback;
    LOGF("audio client registered (callback param 0x{:X})", param);
    std::thread(AudioThread).detach();
}

void XAudioSubmitFrame(void*) { g_framesSubmitted++; }

uint32_t XAudioRegisterRenderDriverClient(be<uint32_t>* callback, be<uint32_t>* driver)
{
    *driver = AUDIO_DRIVER_KEY;
    XAudioRegisterClient(g_memory.FindFunction(*callback), callback[1]);
    return 0;
}

uint32_t XAudioUnregisterRenderDriverClient(uint32_t driver) { return 0; }

uint32_t XAudioSubmitRenderDriverFrame(uint32_t driver, void* samples)
{
    XAudioSubmitFrame(samples);
    return 0;
}

uint64_t KfpAudioFramesSubmitted() { return g_framesSubmitted.load(); }
