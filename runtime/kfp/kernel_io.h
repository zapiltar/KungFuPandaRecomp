#pragma once
#include <filesystem>
#include <cstdint>

// Builds the case-insensitive index of the extracted disc. Call once at startup.
void KfpIndexDisc(const std::filesystem::path& gameDir);
uint32_t KfpFileOpenCount();
