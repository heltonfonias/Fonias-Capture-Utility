#include "cameras.h"

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <objbase.h>

namespace fonias {
namespace {

const std::wstring Classes = L"SOFTWARE\\Classes\\CLSID\\";
constexpr DWORD ConfigVersion = 1;

struct StoredSettings {
    DWORD version;
    Profile profile;
    DWORD enabled;
};

std::wstring GuidString(const GUID& id) {
    wchar_t text[40];
    StringFromGUID2(id, text, ARRAYSIZE(text));
    return text;
}

std::wstring CameraKey(Channel channel) {
    return L"Camera" + std::to_wstring(channel + 1);
}

std::wstring SettingsGeneration(Channel channel) {
    const auto key = CameraKey(channel) + L"Generation";
    wchar_t id[40]{};
    DWORD bytes = sizeof(id);
    return RegGetValueW(HKEY_LOCAL_MACHINE, SettingsKey, key.c_str(), RRF_RT_REG_SZ,
        nullptr, id, &bytes) == ERROR_SUCCESS ? id : L"";
}

std::wstring ValueName(Channel channel, const wchar_t* key) {
    return CameraKey(channel) + key + SettingsGeneration(channel);
}

HRESULT SetUserValue(const wchar_t* path, const std::wstring& name, DWORD type, const void* data, DWORD bytes, bool flush) {
    HKEY key{};
    const LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0,
        KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS) return HRESULT_FROM_WIN32(result);
    LONG updated = RegSetValueExW(key, name.c_str(), 0, type, static_cast<const BYTE*>(data), bytes);
    if (updated == ERROR_SUCCESS && flush) updated = RegFlushKey(key);
    RegCloseKey(key);
    return HRESULT_FROM_WIN32(updated);
}

HRESULT SetPreference(const std::wstring& name, DWORD type, const void* data, DWORD bytes, bool flush = true) {
    return SetUserValue(SettingsKey, name, type, data, bytes, flush);
}

std::wstring ReadString(const wchar_t* name) {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

HRESULT DeleteStartupValue(const wchar_t* name) {
    HKEY key{};
    LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, StartupKey, 0, KEY_SET_VALUE, &key);
    if (result == ERROR_SUCCESS) {
        result = RegDeleteValueW(key, name);
        if (result == ERROR_SUCCESS) result = RegFlushKey(key);
        RegCloseKey(key);
    }
    return result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(result);
}

}

bool ValidMode(VideoMode mode) {
    return ValidSize(mode.size) && mode.numerator > 0 && mode.denominator > 0 &&
        FramesPerSecond(mode) >= 1.0 && FramesPerSecond(mode) <= 1000.0;
}

bool ValidProfile(const Profile& profile) {
    return ValidMode(ModeOf(profile)) && std::ranges::find(Formats, profile.format) != std::end(Formats);
}

static Profile ReadOldProfile(Channel channel) {
    Profile profile;
    DWORD bytes = sizeof(profile);
    const auto key = ValueName(channel, L"Profile");
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY,
        nullptr, &profile, &bytes) != ERROR_SUCCESS) return {};
    if (bytes == offsetof(Profile, fpsDenominator)) profile.fpsDenominator = 1;
    else if (bytes != sizeof(profile)) return {};
    if (!ValidProfile(profile)) return {};
    return profile;
}

std::vector<VideoMode> ReadModes(Channel channel) {
    DWORD bytes{};
    const auto key = ValueName(channel, L"Modes");
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY,
        nullptr, nullptr, &bytes) != ERROR_SUCCESS || !bytes || bytes % sizeof(VideoMode) != 0 ||
        bytes > 32'768 * sizeof(VideoMode)) return {};
    std::vector<VideoMode> modes(bytes / sizeof(VideoMode));
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY,
        nullptr, modes.data(), &bytes) != ERROR_SUCCESS || bytes != modes.size() * sizeof(VideoMode)) return {};
    std::erase_if(modes, [](VideoMode mode) { return !ValidMode(mode); });
    return modes;
}

HRESULT SaveModes(Channel channel, const std::vector<VideoMode>& modes) {
    return SetPreference(ValueName(channel, L"Modes"), REG_BINARY, modes.data(),
        static_cast<DWORD>(modes.size() * sizeof(VideoMode)), false);
}

static std::wstring ReadOldInput(Channel channel) {
    const auto key = ValueName(channel, L"Input");
    const auto value = ReadString(key.c_str());
    if (!value.empty() || RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(),
        RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS) return value;
    if (channel < DefaultCameraCount) return ReadString(channel == 0 ? L"CameraInput" : L"SecondPcInput");
    return {};
}

CameraSettings ReadCameraSettings(Channel channel) {
    const auto key = ValueName(channel, L"Settings");
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY, nullptr, nullptr, &bytes) ==
        ERROR_SUCCESS && bytes >= sizeof(StoredSettings) && bytes <= sizeof(StoredSettings) + 32768 * sizeof(wchar_t) &&
        (bytes - sizeof(StoredSettings)) % sizeof(wchar_t) == 0) {
        std::vector<BYTE> data(bytes);
        if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, key.c_str(), RRF_RT_REG_BINARY, nullptr, data.data(), &bytes) ==
            ERROR_SUCCESS && bytes == data.size()) {
            StoredSettings settings{};
            std::memcpy(&settings, data.data(), sizeof(settings));
            if (settings.version == ConfigVersion && ValidProfile(settings.profile)) {
                std::wstring input((bytes - sizeof(settings)) / sizeof(wchar_t), L'\0');
                std::memcpy(input.data(), data.data() + sizeof(settings), input.size() * sizeof(wchar_t));
                return {settings.profile, std::move(input), settings.enabled != 0};
            }
        }
    }
    return SettingsGeneration(channel).empty() ?
        CameraSettings{ReadOldProfile(channel), ReadOldInput(channel), false} : CameraSettings{};
}

Profile ReadProfile(Channel channel) {
    return ReadCameraSettings(channel).profile;
}

MonitorSettings ReadMonitorSettings(Channel channel) {
    const auto data = ReadString(ValueName(channel, L"Monitor").c_str());
    if (data.size() < 5 || (data[0] != L'0' && data[0] != L'1') || data[4] != L'|' ||
        data.find_first_not_of(L"0123456789", 1) != 4) return {};
    const int volume = _wtoi(data.c_str() + 1);
    if (volume > 100) return {};
    return {data.substr(5), volume, data[0] == L'1'};
}

HRESULT SaveMonitorSettings(Channel channel, const MonitorSettings& settings) {
    if (settings.volume < 0 || settings.volume > 100) return E_INVALIDARG;
    wchar_t prefix[6]{};
    swprintf_s(prefix, L"%d%03d|", int(settings.muted), settings.volume);
    const auto data = prefix + settings.endpoint;
    // One registry write keeps the selected device, mute and volume consistent during a drag.
    return SetPreference(ValueName(channel, L"Monitor"), REG_SZ, data.c_str(),
        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)), false);
}

HRESULT SaveCameraSettings(Channel channel, const CameraSettings& settings) {
    if (!ValidProfile(settings.profile) || settings.input.size() > 32768) return E_INVALIDARG;
    const StoredSettings stored{ConfigVersion, settings.profile, settings.enabled};
    const auto inputBytes = settings.input.size() * sizeof(wchar_t);
    std::vector<BYTE> data(sizeof(stored) + inputBytes);
    std::memcpy(data.data(), &stored, sizeof(stored));
    std::memcpy(data.data() + sizeof(stored), settings.input.data(), inputBytes);
    return SetPreference(ValueName(channel, L"Settings"), REG_BINARY, data.data(), static_cast<DWORD>(data.size()));
}

bool ValidCameraName(const std::wstring& name) {
    return !name.empty() && name.size() <= MaxCameraName && !iswspace(name.front()) &&
        !iswspace(name.back()) && std::ranges::none_of(name, [](wchar_t value) { return iswcntrl(value); });
}

std::wstring ReadCameraName(Channel channel) {
    wchar_t text[MaxCameraName + 1]{};
    DWORD bytes = sizeof(text);
    const auto key = CameraCategoryPath(channel);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"FriendlyName", RRF_RT_REG_SZ,
        nullptr, text, &bytes) == ERROR_SUCCESS && ValidCameraName(text)) {
        const std::wstring name = text;
        if (!((channel == 0 && name == L"Fonias Camera") || (channel == 1 && name == L"Fonias Second PC")) ||
            InstalledProtocol() >= 2) return name;
    }
    return CameraNames[channel];
}

std::wstring CameraClassPath(Channel channel) {
    return Classes + GuidString(CameraIds[channel]);
}

std::wstring CameraCategoryPath(Channel channel) {
    return Classes + GuidString(VideoInputCategory) + L"\\Instance\\" + GuidString(CameraIds[channel]);
}

std::bitset<MaxCameraCount> RegisteredCameraSlots() {
    std::bitset<MaxCameraCount> slots;
    for (Channel channel = 0; channel < MaxCameraCount; ++channel) {
        const auto category = CameraCategoryPath(channel);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, category.c_str(), L"FilterData", RRF_RT_REG_BINARY, nullptr,
                nullptr, nullptr) == ERROR_SUCCESS) slots.set(channel);
    }
    return slots;
}

std::filesystem::path InstalledDriverModule() {
    wchar_t module[MAX_PATH]{};
    DWORD bytes = sizeof(module);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, SettingsKey, L"DriverModule", RRF_RT_REG_SZ,
        nullptr, module, &bytes) != ERROR_SUCCESS) return {};
    return module;
}

HRESULT RenewCameraSettings(Channel channel) {
    GUID generation{};
    const HRESULT result = CoCreateGuid(&generation);
    if (FAILED(result)) return result;
    const auto id = GuidString(generation);
    const auto key = CameraKey(channel) + L"Generation";
    return HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_LOCAL_MACHINE, SettingsKey, key.c_str(), REG_SZ, id.c_str(),
        static_cast<DWORD>((id.size() + 1) * sizeof(wchar_t))));
}

DWORD InstalledProtocol() {
    DWORD version{};
    DWORD bytes = sizeof(version);
    RegGetValueW(HKEY_LOCAL_MACHINE, SettingsKey, L"CameraProtocol", RRF_RT_REG_DWORD, nullptr, &version, &bytes);
    return version;
}

bool PreviewEnabled() {
    DWORD enabled{1};
    DWORD bytes = sizeof(enabled);
    RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"PreviewEnabled", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes);
    return enabled != 0;
}

HRESULT SavePreviewEnabled(bool enabled) {
    const DWORD value = enabled;
    return SetPreference(L"PreviewEnabled", REG_DWORD, &value, sizeof(value));
}

bool GameModeEnabled() {
    DWORD enabled{}, bytes = sizeof(enabled);
    return RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"FullscreenGameMode", RRF_RT_REG_DWORD,
        nullptr, &enabled, &bytes) == ERROR_SUCCESS && enabled != 0;
}

HRESULT SaveGameMode(bool enabled) {
    const DWORD value = enabled;
    return SetPreference(L"FullscreenGameMode", REG_DWORD, &value, sizeof(value));
}

bool KeepInTray() {
    DWORD enabled{1};
    DWORD bytes = sizeof(enabled);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"KeepInTray", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes) != ERROR_SUCCESS) {
        return true;
    }
    return enabled != 0;
}

HRESULT SaveKeepInTray(bool enabled) {
    const DWORD value = enabled;
    return SetPreference(L"KeepInTray", REG_DWORD, &value, sizeof(value));
}

Language ReadLanguage() {
    DWORD value{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, L"InterfaceLanguage", RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS) {
        return Language::English;
    }
    return ParseLanguage(value);
}

HRESULT SaveLanguage(Language language) {
    const auto value = static_cast<DWORD>(language);
    return SetPreference(L"InterfaceLanguage", REG_DWORD, &value, sizeof(value));
}

bool StartWithWindows() {
    for (const auto name : {ProductName, LegacyStartupName}) {
        if (RegGetValueW(HKEY_CURRENT_USER, StartupKey, name, RRF_RT_REG_SZ,
            nullptr, nullptr, nullptr) == ERROR_SUCCESS) return true;
    }
    return false;
}

HRESULT SaveStartWithWindows(bool enabled) {
    if (!enabled) {
        const HRESULT result = DeleteStartupValue(ProductName);
        return SUCCEEDED(result) ? DeleteStartupValue(LegacyStartupName) : result;
    }
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return HRESULT_FROM_WIN32(GetLastError());
    const auto command = L"\"" + std::wstring(executable, length) + L"\"";
    const HRESULT result = SetUserValue(StartupKey, ProductName, REG_SZ, command.c_str(),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)), true);
    return SUCCEEDED(result) ? DeleteStartupValue(LegacyStartupName) : result;
}

void MigrateStartupName() {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, StartupKey, LegacyStartupName, RRF_RT_REG_SZ,
        nullptr, nullptr, &bytes) != ERROR_SUCCESS || !bytes || bytes > 32768 * sizeof(wchar_t)) return;
    if (RegGetValueW(HKEY_CURRENT_USER, StartupKey, ProductName, RRF_RT_REG_SZ,
        nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        DeleteStartupValue(LegacyStartupName);
        return;
    }
    std::wstring command(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, StartupKey, LegacyStartupName, RRF_RT_REG_SZ,
        nullptr, command.data(), &bytes) == ERROR_SUCCESS &&
        SUCCEEDED(SetUserValue(StartupKey, ProductName, REG_SZ, command.data(), bytes, true))) {
        DeleteStartupValue(LegacyStartupName);
    }
}

}
