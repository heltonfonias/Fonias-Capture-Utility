#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace fonias {

inline constexpr wchar_t AppVersion[] = FONIAS_VERSION;

struct UpdateRelease {
    std::wstring version;
    std::wstring notes;
    std::wstring digest;
    uint32_t bytes{};
};

std::optional<UpdateRelease> CheckForUpdate();
std::filesystem::path DownloadUpdate(const UpdateRelease& release);
bool ApplyUpdate(const std::filesystem::path& installer);
void DiscardUpdate(const std::filesystem::path& installer);

}
