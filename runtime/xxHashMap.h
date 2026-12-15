#pragma once
// UnleashedRecomp uses ankerl::unordered_dense here; std::unordered_map is enough for us.
#include <unordered_map>
#include <xxhash.h>

template<typename T>
using xxHashMap = std::unordered_map<XXH64_hash_t, T>;
