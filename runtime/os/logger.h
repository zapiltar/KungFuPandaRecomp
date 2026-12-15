#pragma once
// Minimal logger with the same macro names UnleashedRecomp's kernel code uses.
#include <cstdio>
#include <mutex>
#include <fmt/core.h>

namespace kfp::log
{
    inline std::mutex& Mutex() { static std::mutex m; return m; }
    inline FILE*& File() { static FILE* f = nullptr; return f; }

    inline void Write(const char* tag, const char* func, const std::string& msg)
    {
        std::lock_guard lock(Mutex());
        std::fprintf(stdout, "[%s] %s: %s\n", tag, func, msg.c_str());
        if (File())
        {
            std::fprintf(File(), "[%s] %s: %s\n", tag, func, msg.c_str());
            std::fflush(File());
        }
    }
}

#define LOG_IMPL(tag, str)        ::kfp::log::Write(tag, __func__, str)
#define LOGF_IMPL(tag, f, ...)    ::kfp::log::Write(tag, __func__, fmt::format(f, __VA_ARGS__))

#define LOG(str)                  LOG_IMPL("info", str)
#define LOGF(f, ...)              LOGF_IMPL("info", f, __VA_ARGS__)
#define LOG_WARNING(str)          LOG_IMPL("warn", str)
#define LOGF_WARNING(f, ...)      LOGF_IMPL("warn", f, __VA_ARGS__)
#define LOG_ERROR(str)            LOG_IMPL("error", str)
#define LOGF_ERROR(f, ...)        LOGF_IMPL("error", f, __VA_ARGS__)

// "Utility" logs mark kernel stubs; KFP_LOG_STUBS=0 hides them.
#ifndef KFP_LOG_STUBS
#define KFP_LOG_STUBS 1
#endif
#if KFP_LOG_STUBS
#define LOG_UTILITY(str)          LOG_IMPL("stub", str)
#define LOGF_UTILITY(f, ...)      LOGF_IMPL("stub", f, __VA_ARGS__)
#else
#define LOG_UTILITY(str)          ((void)0)
#define LOGF_UTILITY(f, ...)      ((void)0)
#endif
