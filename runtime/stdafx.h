#pragma once
// Precompiled-style common header for the KFP runtime.
// Trimmed from UnleashedRecomp's stdafx.h (GPL-3.0): no SDL/ImGui/video/UI dependencies.

#define NOMINMAX

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#include <sys/mman.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <numeric>
#include <semaphore>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <xbox.h>
#include <xxhash.h>
#include <ppc_recomp_shared.h>
#include <o1heap.h>
#include <fmt/core.h>

#include "framework.h"
#include "mutex.h"
#include "os/logger.h"
