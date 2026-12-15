#pragma once

void KfpRegisterThread(PPCContext* ctx);
void KfpUnregisterThread(PPCContext* ctx);
void KfpSetWaiting(uint32_t timeoutMs, const char* what);
void KfpClearWaiting();
void KfpDumpThreads();

#include <kernel/xdm.h>

// Use pthreads directly on macOS to be able to increase default stack size.
#ifdef __APPLE__
#define USE_PTHREAD 1
#endif

#ifdef USE_PTHREAD
#include <pthread.h>
#endif

#define CURRENT_THREAD_HANDLE uint32_t(-2)

struct GuestThreadContext
{
    PPCContext ppcContext{};
    uint8_t* thread = nullptr;

    GuestThreadContext(uint32_t cpuNumber);
    ~GuestThreadContext();
};

struct GuestThreadParams
{
    uint32_t function;
    uint32_t value;
    uint32_t flags;
};

struct GuestThreadHandle : KernelObject
{
    GuestThreadParams params;
    std::atomic<bool> suspended;
    std::atomic<bool> finished{ false };
    // KFP: 0 running, 1 finished, 2 handle closed while running (the thread frees itself on exit)
    std::atomic<int> lifetime{ 0 };
#ifdef USE_PTHREAD
    pthread_t thread;
#else
    std::thread thread;
#endif

    GuestThreadHandle(const GuestThreadParams& params);
    ~GuestThreadHandle() override;

    uint32_t GetThreadId() const;

    // NtClose on a thread handle: true if the thread is still running and now owns the cleanup.
    bool CloseWhileRunning()
    {
        int expected = 0;
        return lifetime.compare_exchange_strong(expected, 2);
    }

    bool IsSignaled() override { return finished; }
    bool TryAcquire() override { return finished; }
};

struct GuestThread
{
    static uint32_t Start(const GuestThreadParams& params);
    static GuestThreadHandle* Start(const GuestThreadParams& params, uint32_t* threadId);

    static uint32_t GetCurrentThreadId();
    static void SetLastError(uint32_t error);

#ifdef _WIN32
    static void SetThreadName(uint32_t threadId, const char* name);
#endif
};
