#include "cameras.h"

#include <algorithm>
#include <iterator>
#include <objbase.h>

namespace fonias {
namespace {

const std::wstring Classes = L"SOFTWARE\\Classes\\CLSID\\";

std::wstring GuidString(const GUID& id) {
    wchar_t text[40];
    StringFromGUID2(id, text, ARRAYSIZE(text));
    return text;
}

std::wstring ValueName(Channel channel, const wchar_t* key) {
    return L"Camera" + std::to_wstring(channel + 1) + key;
}

HRESULT SetPreference(const std::wstring& name, DWORD type, const void* data, DWORD bytes) {
    HKEY key{};
    const LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey, 0, nullptr, 0,
        KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS) return HRESULT_FROM_WIN32(result);
    const LONG updated = RegSetValueExW(key, name.c_str(), 0, type, static_cast<const BYTE*>(data), bytes);
    RegCloseKey(key);
    return HRESULT_FROM_WIN32(updated);
}

std::wstring ReadString(const wchar_t* name) {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

}

bool ValidProfile(const Profile& profile) {
    return std::ranges::find(Resolutions, profile.size) != std::end(Resolutions) &&
        std::ranges::find(FrameRates, profile.fps) != std::end(FrameRates) &&
        std::ranges::find(Formats, profile.format) != std::end(Formats);
}

Profile ReadProfile(Channel channel) {
    Profile profile;
    DWORD bytes = sizeof(profile);
    const auto key = ValueName(channel, L"Profile");
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY,
        nullptr, &profile, &bytes) != ERROR_SUCCESS || bytes != sizeof(profile) || !ValidProfile(profile)) return {};
    return profile;
}

HRESULT SaveProfile(Channel channel, const Profile& profile) {
    if (!ValidProfile(profile)) return E_INVALIDARG;
    return SetPreference(ValueName(channel, L"Profile"), REG_BINARY, &profile, sizeof(profile));
}

std::wstring ReadInput(Channel channel) {
    const auto key = ValueName(channel, L"Input");
    const auto value = ReadString(key.c_str());
    if (!value.empty() || RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(),
        RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS) return value;
    if (channel < DefaultCameraCount) return ReadString(channel == 0 ? L"CameraInput" : L"SecondPcInput");
    return {};
}

HRESULT SaveInput(Channel channel, const std::wstring& id) {
    return SetPreference(ValueName(channel, L"Input"), REG_SZ, id.c_str(),
        static_cast<DWORD>((id.size() + 1) * sizeof(wchar_t)));
}

std::wstring CameraClassPath(Channel channel) {
    return Classes + GuidString(CameraIds[channel]);
}

std::wstring CameraCategoryPath(Channel channel) {
    return Classes + GuidString(VideoInputCategory) + L"\\Instance\\" + GuidString(CameraIds[channel]);
}

unsigned InstalledCameraCount() {
    unsigned count = 0;
    for (; count < MaxCameraCount; ++count) {
        const auto category = CameraCategoryPath(count);
        const auto classPath = CameraClassPath(count) + L"\\InprocServer32";
        wchar_t module[MAX_PATH];
        DWORD bytes = sizeof(module);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, category.c_str(), L"FilterData", RRF_RT_REG_BINARY, nullptr,
                nullptr, nullptr) != ERROR_SUCCESS ||
            RegGetValueW(HKEY_LOCAL_MACHINE, classPath.c_str(), nullptr, RRF_RT_REG_SZ, nullptr,
                module, &bytes) != ERROR_SUCCESS || GetFileAttributesW(module) == INVALID_FILE_ATTRIBUTES) break;
    }
    return count;
}

DWORD InstalledProtocol() {
    DWORD version{};
    DWORD bytes = sizeof(version);
    RegGetValueW(HKEY_LOCAL_MACHINE, SettingsKey, L"CameraProtocol", RRF_RT_REG_DWORD, nullptr, &version, &bytes);
    return version;
}

}
