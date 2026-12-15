#pragma once
// Minimal stand-in for UnleashedRecomp's Config: only the settings the kernel code reads.

enum class ELanguage : uint32_t
{
    Unknown = 0, English = 1, Japanese = 2, German = 3, French = 4, Spanish = 5, Italian = 6
};

template<typename T>
struct ConfigValue
{
    T Value;
    operator T() const { return Value; }
    bool operator==(T other) const { return Value == other; }
};

namespace Config
{
    inline ConfigValue<ELanguage> Language{ ELanguage::English };
    inline ConfigValue<bool> Vibration{ true };
}
