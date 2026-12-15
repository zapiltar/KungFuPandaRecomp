#pragma once
#include <filesystem>

// Folder holding the extracted disc (default.xex, levels/, Audio/, ...). Set at startup.
inline std::filesystem::path& GamePathStorage() { static std::filesystem::path p; return p; }
inline std::filesystem::path& UserPathStorage() { static std::filesystem::path p; return p; }

inline const std::filesystem::path& GetGamePath() { return GamePathStorage(); }
inline const std::filesystem::path& GetUserPath() { return UserPathStorage(); }

// Save data (XCONTENTTYPE_SAVEDATA content roots).
inline std::filesystem::path GetSavePath(bool) { return GetUserPath() / "save"; }
