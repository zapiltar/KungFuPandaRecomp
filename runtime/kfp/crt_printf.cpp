// Real sprintf / vsprintf / _vsnprintf for the guest (UnleashedRecomp stubs these).
// Xbox 360 varargs: each argument occupies one 64-bit slot, first in r3..r10 (after
// the fixed arguments), then in the caller's parameter area at r1+0x54+8n; a va_list
// is a pointer to consecutive 8-byte big-endian slots. Doubles travel as their bits.
#include <stdafx.h>
#include <kernel/function.h>
#include <kernel/memory.h>
#include <cpu/ppc_context.h>

namespace
{
    struct ArgSource
    {
        virtual uint64_t Next() = 0;
    };

    struct RegisterArgs final : ArgSource
    {
        PPCContext& ctx; uint8_t* base; size_t index;
        RegisterArgs(PPCContext& c, uint8_t* b, size_t first) : ctx(c), base(b), index(first) {}
        uint64_t Next() override
        {
            size_t i = index++;
            // PPCContext does not store r3..r10 contiguously (r3, r0, r1, r2, r4...).
            PPCRegister* regs[8] = { &ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10 };
            if (i < 8) return regs[i]->u64;
            return ByteSwap(*(uint64_t*)(base + ctx.r1.u32 + 0x54 + (i - 8) * 8 - 4)); // slot is 8 bytes, value right-aligned
        }
    };

    struct VaListArgs final : ArgSource
    {
        uint8_t* p;
        explicit VaListArgs(uint8_t* ptr) : p(ptr) {}
        uint64_t Next() override
        {
            uint64_t v = ByteSwap(*(uint64_t*)p);
            p += 8;
            return v;
        }
    };

    std::string Format(const char* fmt, ArgSource& args, uint8_t* base)
    {
        std::string out;
        for (const char* f = fmt; *f; f++)
        {
            if (*f != '%') { out += *f; continue; }
            if (f[1] == '%') { out += '%'; f++; continue; }

            // Collect the spec: flags, width, precision, length, conversion.
            std::string spec = "%";
            f++;
            while (*f && strchr("-+ #0", *f)) spec += *f++;
            if (*f == '*') { spec += std::to_string((int32_t)args.Next()); f++; }
            while (*f >= '0' && *f <= '9') spec += *f++;
            if (*f == '.')
            {
                spec += *f++;
                if (*f == '*') { spec += std::to_string((int32_t)args.Next()); f++; }
                while (*f >= '0' && *f <= '9') spec += *f++;
            }
            int longs = 0; bool half = false, i64 = false;
            while (*f && strchr("hlLqjztI", *f))
            {
                if (*f == 'l') longs++;
                else if (*f == 'h') half = true;
                else if (*f == 'q' || *f == 'L') longs = 2;
                else if (*f == 'I' && f[1] == '6' && f[2] == '4') { i64 = true; f += 2; }
                f++;
            }
            if (!*f) break;
            char conv = *f;
            char buf[512];
            uint64_t v;
            switch (conv)
            {
            case 'd': case 'i':
                v = args.Next();
                if (longs >= 2 || i64) snprintf(buf, sizeof buf, (spec + "lld").c_str(), (long long)v);
                else snprintf(buf, sizeof buf, (spec + "d").c_str(), half ? (int)(int16_t)v : (int)(int32_t)v);
                out += buf; break;
            case 'u': case 'x': case 'X': case 'o':
                v = args.Next();
                if (longs >= 2 || i64) snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), (unsigned long long)v);
                else snprintf(buf, sizeof buf, (spec + conv).c_str(), half ? (unsigned)(uint16_t)v : (unsigned)(uint32_t)v);
                out += buf; break;
            case 'c':
                v = args.Next();
                snprintf(buf, sizeof buf, (spec + "c").c_str(), (int)(uint8_t)v);
                out += buf; break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            {
                v = args.Next();
                double d; memcpy(&d, &v, 8);
                snprintf(buf, sizeof buf, (spec + conv).c_str(), d);
                out += buf; break;
            }
            case 'p':
                v = args.Next();
                snprintf(buf, sizeof buf, "%08X", (uint32_t)v);
                out += buf; break;
            case 's': case 'S':
            {
                uint32_t ptr = (uint32_t)args.Next();
                std::string s;
                if (!ptr) s = "(null)";
                else if (conv == 'S' || longs) { for (auto* w = (uint16_t*)(base + ptr); *w; w++) s += (char)ByteSwap(*w); }
                else s = (const char*)(base + ptr);
                std::string full;
                full.resize(s.size() + 256);
                int n = snprintf(full.data(), full.size(), (spec + "s").c_str(), s.c_str());
                full.resize(std::max(0, n));
                out += full; break;
            }
            case 'n':
                args.Next(); break; // never write through %n
            default:
                out += spec; out += conv; break;
            }
        }
        return out;
    }

    uint32_t Emit(uint8_t* base, uint32_t dst, int64_t size, const std::string& s)
    {
        if (size < 0) // unbounded sprintf
        {
            memcpy(base + dst, s.c_str(), s.size() + 1);
            return (uint32_t)s.size();
        }
        if (size == 0) return (uint32_t)-1;
        size_t n = std::min<size_t>(s.size(), (size_t)size);
        memcpy(base + dst, s.data(), n);
        if (n < (size_t)size) base[dst + n] = 0;
        return s.size() > (size_t)size ? (uint32_t)-1 : (uint32_t)s.size();  // MSVC _vsnprintf semantics
    }
}

// int sprintf(char* dst, const char* fmt, ...)
PPC_FUNC(__imp__sprintf)
{
    RegisterArgs args(ctx, base, 2);
    ctx.r3.u64 = Emit(base, ctx.r3.u32, -1, Format((const char*)(base + ctx.r4.u32), args, base));
}

// int vsprintf(char* dst, const char* fmt, va_list)
PPC_FUNC(__imp__vsprintf)
{
    VaListArgs args(base + ctx.r5.u32);
    ctx.r3.u64 = Emit(base, ctx.r3.u32, -1, Format((const char*)(base + ctx.r4.u32), args, base));
}

// int _vsnprintf(char* dst, size_t n, const char* fmt, va_list)
PPC_FUNC(__imp___vsnprintf)
{
    VaListArgs args(base + ctx.r6.u32);
    ctx.r3.u64 = Emit(base, ctx.r3.u32, ctx.r4.u32, Format((const char*)(base + ctx.r5.u32), args, base));
}

// SEH: no structured exception handling on the host side; keep searching.
PPC_FUNC(__imp____C_specific_handler)
{
    ctx.r3.u64 = 1; // ExceptionContinueSearch
}
