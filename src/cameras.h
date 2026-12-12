#pragma once

#include "video.h"
#include "localization.h"

#include <array>
#include <bitset>
#include <filesystem>

namespace fonias {

inline constexpr wchar_t SettingsKey[] = L"Software\\Fonias Capture Utility";
inline constexpr wchar_t StartupKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr wchar_t ProductName[] = L"Fonias Capture Utility";
inline constexpr wchar_t LegacyStartupName[] = L"Fonias Capture";
inline constexpr size_t MaxCameraName = 60;
inline constexpr wchar_t SetupMutex[] = L"Global\\FoniasCaptureUtility.Setup";
inline constexpr DWORD CameraProtocol = 4;
inline constexpr GUID VideoInputCategory = {0x860bb310, 0x5d01, 0x11d0, {0xbd, 0x3b, 0x00, 0xa0, 0xc9, 0x11, 0xce, 0x86}};

inline constexpr auto CameraIds = [] {
    std::array<GUID, MaxCameraCount> ids{};
    // Preserve the original two COM identities when upgrading.
    ids[0] = {0x546b1fd1, 0x558e, 0x4d54, {0xaf, 0xac, 0x96, 0x6c, 0x96, 0x95, 0xf5, 0x70}};
    ids[1] = {0x943f1c06, 0x1833, 0x43a7, {0xa7, 0xe4, 0xbb, 0xa7, 0x20, 0x88, 0x0a, 0xa9}};
    for (unsigned i = 2; i < ids.size(); ++i) {
        ids[i] = {0xb3c88800 + i, 0x14ca, 0x47bb, {0x86, 0x29, 0x39, 0xd0, 0xca, 0x44, 0x37, 0x91}};
    }
    return ids;
}();

inline constexpr const wchar_t* CameraNames[MaxCameraCount] = {
    L"Fonias Virtual Camera 1", L"Fonias Virtual Camera 2", L"Fonias Virtual Camera 3", L"Fonias Virtual Camera 4",
    L"Fonias Virtual Camera 5", L"Fonias Virtual Camera 6", L"Fonias Virtual Camera 7", L"Fonias Virtual Camera 8",
    L"Fonias Virtual Camera 9", L"Fonias Virtual Camera 10", L"Fonias Virtual Camera 11", L"Fonias Virtual Camera 12",
    L"Fonias Virtual Camera 13", L"Fonias Virtual Camera 14", L"Fonias Virtual Camera 15", L"Fonias Virtual Camera 16",
};

inline constexpr Size Resolutions[] = {{1280, 720}, {1920, 1080}, {960, 540}, {640, 480}, {640, 360}};
inline constexpr int FrameRates[] = {30, 60, 24, 25, 50};
inline constexpr PixelFormat Formats[] = {PixelFormat::Nv12, PixelFormat::Yuy2, PixelFormat::Rgb24};
inline constexpr const wchar_t* FormatNames[] = {L"NV12", L"YUY2", L"RGB24"};

struct Profile {
    Size size{1280, 720};
    int fps{30};
    PixelFormat format{PixelFormat::Nv12};
    int fpsDenominator{1};
    bool operator==(const Profile&) const = default;
};

struct VideoMode {
    Size size;
    int numerator;
    int denominator;
    bool operator==(const VideoMode&) const = default;
};

struct CameraSettings {
    Profile profile;
    std::wstring input;
    bool enabled{};
};

struct MonitorSettings {
    std::wstring endpoint;
    int volume{50};
    bool muted{true};
};

MonitorSettings ReadMonitorSettings(Channel channel);
HRESULT SaveMonitorSettings(Channel channel, const MonitorSettings& settings);

inline VideoMode ModeOf(Profile profile) { return {profile.size, profile.fps, profile.fpsDenominator}; }
inline double FramesPerSecond(VideoMode mode) { return double(mode.numerator) / mode.denominator; }
inline int64_t FrameInterval(VideoMode mode) { return 10'000'000LL * mode.denominator / mode.numerator; }

bool ValidMode(VideoMode mode);
bool ValidProfile(const Profile& profile);
Profile ReadProfile(Channel channel);
CameraSettings ReadCameraSettings(Channel channel);
HRESULT SaveCameraSettings(Channel channel, const CameraSettings& settings);
std::vector<VideoMode> ReadModes(Channel channel);
HRESULT SaveModes(Channel channel, const std::vector<VideoMode>& modes);
std::wstring ReadCameraName(Channel channel);
bool ValidCameraName(const std::wstring& name);
std::wstring CameraClassPath(Channel channel);
std::wstring CameraCategoryPath(Channel channel);
std::bitset<MaxCameraCount> RegisteredCameraSlots();
std::filesystem::path InstalledDriverModule();
HRESULT RenewCameraSettings(Channel channel);
DWORD InstalledProtocol();
bool PreviewEnabled();
bool GameModeEnabled();
HRESULT SaveGameMode(bool enabled);
HRESULT SavePreviewEnabled(bool enabled);
bool KeepInTray();
HRESULT SaveKeepInTray(bool enabled);
Language ReadLanguage();
HRESULT SaveLanguage(Language language);
bool StartWithWindows();
HRESULT SaveStartWithWindows(bool enabled);
void MigrateStartupName();

}
