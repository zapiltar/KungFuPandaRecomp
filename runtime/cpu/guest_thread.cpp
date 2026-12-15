#include <stdafx.h>
#include "guest_thread.h"
#include <kernel/memory.h>
#include <kernel/heap.h>
#include <kernel/function.h>
#include "ppc_context.h"

// ---- KFP thread registry (debug dumps) --------------------------------------
struct KfpThreadInfo { PPCContext* ctx; uint32_t hostId; std::atomic<uint64_t>* waitMs; const char** waitWhat; };
static std::mutex g_threadsMutex;
static std::vector<KfpThreadInfo> g_threads;
thread_local std::atomic<uint64_t> g_kfpWaitMs{ 0 };   // 0 = running, else timeout of the current wait (+1)
thread_local const char* g_kfpWaitWhat = "";

void KfpRegisterThread(PPCContext* ctx)
{
    std::lock_guard lock(g_threadsMutex);
    g_threads.push_back({ ctx, GuestThread::GetCurrentThreadId(), &g_kfpWaitMs, &g_kfpWaitWhat });
}

void KfpUnregisterThread(PPCContext* ctx)
{
    std::lock_guard lock(g_threadsMutex);
    std::erase_if(g_threads, [&](auto& t) { return t.ctx == ctx; });
}

void KfpSetWaiting(uint32_t timeoutMs, const char* what) { g_kfpWaitWhat = what; g_kfpWaitMs = uint64_t(timeoutMs) + 1; }
void KfpClearWaiting() { g_kfpWaitMs = 0; }

void KfpDumpThreads()
{
    std::lock_guard lock(g_threadsMutex);
    for (auto& t : g_threads)
    {
        uint64_t w = t.waitMs->load();
        uint32_t lr1 = (uint32_t)t.ctx->lr;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        uint32_t lr2 = (uint32_t)t.ctx->lr;
        // walk the guest back-chain: [sp] = caller sp, [caller sp - 8] = saved lr (Xbox 360 ABI)
        std::string chain;
        uint32_t sp = t.ctx->r1.u32;
        for (int i = 0; i < 8 && sp && sp < 0xF0000000; i++)
        {
            uint32_t next = ByteSwap(*(uint32_t*)g_memory.Translate(sp));
            if (!next || next <= sp) break;
            uint32_t savedLr = ByteSwap(*(uint32_t*)g_memory.Translate(next - 8));
            if (savedLr >= 0x82000000 && savedLr < 0x83000000) chain += fmt::format(" {:08X}", savedLr);
            sp = next;
        }
        LOGF("thread {:5}: {} lr {:08X}{} ctr {:08X} r3 {:08X} sp {:08X} | callers{}", t.hostId,
            w ? (w == 0x100000000ull ? fmt::format("WAIT(inf {})", *t.waitWhat) : fmt::format("WAIT({}ms {})", w - 1, *t.waitWhat)) : std::string("RUN      "),
            lr1, lr1 != lr2 ? fmt::format("->{:08X}", lr2) : std::string(), t.ctx->ctr.u32, t.ctx->r3.u32, t.ctx->r1.u32, chain);
    }
}

constexpr size_t PCR_SIZE = 0xAB0;
constexpr size_t TLS_SIZE = 0x100;
constexpr size_t TEB_SIZE = 0x2E0;
constexpr size_t STACK_SIZE = 0x40000;
constexpr size_t TOTAL_SIZE = PCR_SIZE + TLS_SIZE + TEB_SIZE + STACK_SIZE;

constexpr size_t TEB_OFFSET = PCR_SIZE + TLS_SIZE;

GuestThreadContext::GuestThreadContext(uint32_t cpuNumber)
{
    assert(thread == nullptr);

    thread = (uint8_t*)g_userHeap.Alloc(TOTAL_SIZE);
    memset(thread, 0, TOTAL_SIZE);

    *(uint32_t*)thread = ByteSwap(g_memory.MapVirtual(thread + PCR_SIZE)); // tls pointer
    *(uint32_t*)(thread + 0x100) = ByteSwap(g_memory.MapVirtual(thread + PCR_SIZE + TLS_SIZE)); // teb pointer
    *(thread + 0x10C) = cpuNumber;

    *(uint32_t*)(thread + PCR_SIZE + 0x10) = 0xFFFFFFFF; // that one TLS entry that felt quirky
    *(uint32_t*)(thread + PCR_SIZE + TLS_SIZE + 0x14C) = ByteSwap(GuestThread::GetCurrentThreadId()); // thread id

    ppcContext.r1.u64 = g_memory.MapVirtual(thread + PCR_SIZE + TLS_SIZE + TEB_SIZE + STACK_SIZE); // stack pointer
    ppcContext.r13.u64 = g_memory.MapVirtual(thread);
    ppcContext.fpscr.loadFromHost();

    assert(GetPPCContext() == nullptr);
    SetPPCContext(ppcContext);
    KfpRegisterThread(&ppcContext);
}

GuestThreadContext::~GuestThreadContext()
{
    KfpUnregisterThread(&ppcContext);
    g_userHeap.Free(thread);
}

#ifdef USE_PTHREAD
static size_t GetStackSize()
{
    // Cache as this should not change.
    static size_t stackSize = 0;
    if (stackSize == 0)
    {
        // 8 MiB is a typical default.
        constexpr auto defaultSize = 8 * 1024 * 1024;
        struct rlimit lim;
        const auto ret = getrlimit(RLIMIT_STACK, &lim);
        if (ret == 0 && lim.rlim_cur < defaultSize)
        {
            // Use what the system allows.
            stackSize = lim.rlim_cur;
        }
        else
        {
            stackSize = defaultSize;
        }
    }
    return stackSize;
}

static void* GuestThreadFunc(void* arg)
{
    GuestThreadHandle* hThread = (GuestThreadHandle*)arg;
#else
static void GuestThreadFunc(GuestThreadHandle* hThread)
{
#endif
    hThread->suspended.wait(true);
    GuestThread::Start(hThread->params);
    hThread->finished = true;
    KfpNotifyWaiters();
    if (hThread->lifetime.exchange(1) == 2)
    {
        // The guest closed our handle while we ran: nobody can wait on us any more.
#ifdef USE_PTHREAD
        pthread_detach(hThread->thread);
#else
        hThread->thread.detach();
#endif
        DestroyKernelObject(hThread);
    }
#ifdef USE_PTHREAD
    return nullptr;
#endif
}

GuestThreadHandle::GuestThreadHandle(const GuestThreadParams& params)
    : params(params), suspended((params.flags & 0x1) != 0)
#ifdef USE_PTHREAD
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, GetStackSize());
    const auto ret = pthread_create(&thread, &attr, GuestThreadFunc, this);
    if (ret != 0) {
        fprintf(stderr, "pthread_create failed with error code 0x%X.\n", ret);
        return;
    }
}
#else
      , thread(GuestThreadFunc, this)
{
}
#endif

GuestThreadHandle::~GuestThreadHandle()
{
#ifdef USE_PTHREAD
    pthread_join(thread, nullptr);
#else
    if (thread.joinable())
        thread.join();
#endif
}

template <typename ThreadType>
static uint32_t CalcThreadId(const ThreadType& id)
{
    if constexpr (sizeof(id) == 4)
        return *reinterpret_cast<const uint32_t*>(&id);
    else
        return XXH32(&id, sizeof(id), 0);
}

uint32_t GuestThreadHandle::GetThreadId() const
{
#ifdef USE_PTHREAD
    return CalcThreadId(thread);
#else
    return CalcThreadId(thread.get_id());
#endif
}

// KFP: thread waits go through the shared wait engine (TryAcquire = finished), so
// finite timeouts and waits on several threads work. The destructor still joins.

uint32_t GuestThread::Start(const GuestThreadParams& params)
{
    const auto procMask = (uint8_t)(params.flags >> 24);
    const auto cpuNumber = procMask == 0 ? 0 : 7 - std::countl_zero(procMask);

    GuestThreadContext ctx(cpuNumber);
    ctx.ppcContext.r3.u64 = params.value;

    g_memory.FindFunction(params.function)(ctx.ppcContext, g_memory.base);

    return ctx.ppcContext.r3.u32;
}

GuestThreadHandle* GuestThread::Start(const GuestThreadParams& params, uint32_t* threadId)
{
    auto hThread = CreateKernelObject<GuestThreadHandle>(params);

    if (threadId != nullptr)
    {
        *threadId = hThread->GetThreadId();
    }

    return hThread;
}

uint32_t GuestThread::GetCurrentThreadId()
{
#ifdef USE_PTHREAD
    return CalcThreadId(pthread_self());
#else
    return CalcThreadId(std::this_thread::get_id());
#endif
}

void GuestThread::SetLastError(uint32_t error)
{
    auto* thread = (char*)g_memory.Translate(GetPPCContext()->r13.u32);
    if (*(uint32_t*)(thread + 0x150))
    {
        // Program doesn't want errors
        return;
    }

    // TEB + 0x160 : Win32LastError
    *(uint32_t*)(thread + TEB_OFFSET + 0x160) = ByteSwap(error);
}

#ifdef _WIN32
void GuestThread::SetThreadName(uint32_t threadId, const char* name)
{
#pragma pack(push,8)
    const DWORD MS_VC_EXCEPTION = 0x406D1388;

    typedef struct tagTHREADNAME_INFO
    {
        DWORD dwType; // Must be 0x1000.
        LPCSTR szName; // Pointer to name (in user addr space).
        DWORD dwThreadID; // Thread ID (-1=caller thread).
        DWORD dwFlags; // Reserved for future use, must be zero.
    } THREADNAME_INFO;
#pragma pack(pop)

    // KFP: clang/mingw has no __try; name the thread with SetThreadDescription instead.
    (void)sizeof(THREADNAME_INFO);
    if (HANDLE h = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, threadId))
    {
        wchar_t wide[64]{};
        for (int i = 0; i < 63 && name[i]; i++) wide[i] = (wchar_t)(unsigned char)name[i];
        SetThreadDescription(h, wide);
        CloseHandle(h);
    }
}
#endif

void SetThreadNameImpl(uint32_t a1, uint32_t threadId, uint32_t* name)
{
#ifdef _WIN32
    GuestThread::SetThreadName(threadId, (const char*)g_memory.Translate(ByteSwap(*name)));
#endif
}

int GetThreadPriorityImpl(GuestThreadHandle* hThread)
{
#ifdef _WIN32
    return GetThreadPriority(hThread == GetKernelObject(CURRENT_THREAD_HANDLE) ? GetCurrentThread() : hThread->thread.native_handle());
#else 
    return 0;
#endif
}

uint32_t SetThreadIdealProcessorImpl(GuestThreadHandle* hThread, uint32_t dwIdealProcessor)
{
    return 0;
}


