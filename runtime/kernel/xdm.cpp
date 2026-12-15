#include <stdafx.h>
#include "xdm.h"
#include "freelist.h"
#include <typeinfo>

Mutex g_kernelLock;

void DestroyKernelObject(KernelObject* obj)
{
    obj->~KernelObject();
    g_userHeap.Free(obj);
}

uint32_t GetKernelHandle(KernelObject* obj)
{
    assert(obj != GetInvalidKernelObject());
    return g_memory.MapVirtual(obj);
}

void DestroyKernelObject(uint32_t handle)
{
    DestroyKernelObject(GetKernelObject(handle));
}

bool IsKernelObject(uint32_t handle)
{
    return (handle & 0x80000000) != 0;
}

bool IsKernelObject(void* obj)
{
    return IsKernelObject(g_memory.MapVirtual(obj));
}

bool IsInvalidKernelObject(void* obj)
{
    return obj == GetInvalidKernelObject();
}

// ---- KFP wait engine -------------------------------------------------------
#include <condition_variable>

static std::mutex g_waitMutex;
static std::condition_variable g_waitCv;

void KfpNotifyWaiters()
{
    {
        std::lock_guard lock(g_waitMutex);
    }
    g_waitCv.notify_all();
}

void KfpSetWaiting(uint32_t timeoutMs, const char* what);
void KfpClearWaiting();

static uint32_t KfpWaitObjectsImpl(KernelObject* const* objects, size_t count, bool waitAll, uint32_t timeoutMs);

uint32_t KfpWaitObjects(KernelObject* const* objects, size_t count, bool waitAll, uint32_t timeoutMs)
{
    if (timeoutMs) KfpSetWaiting(timeoutMs, count ? typeid(*objects[0]).name() : "");
    uint32_t r = KfpWaitObjectsImpl(objects, count, waitAll, timeoutMs);
    KfpClearWaiting();
    return r;
}

static uint32_t KfpWaitObjectsImpl(KernelObject* const* objects, size_t count, bool waitAll, uint32_t timeoutMs)
{
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock lock(g_waitMutex);

    while (true)
    {
        if (waitAll)
        {
            bool all = true;
            for (size_t i = 0; i < count && all; i++)
                all = objects[i]->IsSignaled();
            if (all)
            {
                for (size_t i = 0; i < count; i++)
                    objects[i]->TryAcquire();
                return STATUS_WAIT_0;
            }
        }
        else
        {
            for (size_t i = 0; i < count; i++)
                if (objects[i]->TryAcquire())
                    return STATUS_WAIT_0 + (uint32_t)i;
        }

        if (timeoutMs == 0)
            return STATUS_TIMEOUT;

        if (timeoutMs == INFINITE)
            g_waitCv.wait(lock);
        else if (g_waitCv.wait_until(lock, deadline) == std::cv_status::timeout)
        {
            // one last check so a signal racing the deadline is not lost
            for (size_t i = 0; i < count && !waitAll; i++)
                if (objects[i]->TryAcquire())
                    return STATUS_WAIT_0 + (uint32_t)i;
            return STATUS_TIMEOUT;
        }
    }
}
