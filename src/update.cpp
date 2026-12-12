#include "update.h"

#include <bcrypt.h>
#include <objbase.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <vector>

namespace fonias {
namespace {

constexpr wchar_t InstallerName[] = L"Fonias-Capture-Setup-win-x64.exe";
constexpr wchar_t ReleasePath[] = L"/heltonfonias/Fonias-Capture-Utility/releases";
constexpr uint32_t AssetLimit = 64 * 1024 * 1024;

struct InternetCloser {
    void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
};

using InternetHandle = std::unique_ptr<void, InternetCloser>;

std::vector<BYTE> ReadHttps(const wchar_t* host, const wchar_t* path, size_t limit) {
    const InternetHandle session(WinHttpOpen(L"FoniasCaptureUtility/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 8000)) winrt::throw_last_error();
    const InternetHandle connection(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) winrt::throw_last_error();
    const InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", path, nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) winrt::throw_last_error();
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    DWORD redirects = 3;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &redirects, sizeof(redirects)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) winrt::throw_last_error();
    DWORD status{};
    DWORD bytes = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX)) winrt::throw_last_error();
    if (status != 200) winrt::throw_hresult(E_FAIL);
    std::vector<BYTE> data;
    std::array<BYTE, 64 * 1024> buffer{};
    const auto started = GetTickCount64();
    for (;;) {
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &bytes)) winrt::throw_last_error();
        if (!bytes) return data;
        if (bytes > limit - data.size() || GetTickCount64() - started > 120000) winrt::throw_hresult(E_FAIL);
        data.insert(data.end(), buffer.begin(), buffer.begin() + bytes);
    }
}

std::optional<std::array<unsigned, 3>> ParseVersion(std::wstring_view version) {
    std::array<unsigned, 3> numbers{};
    for (size_t i = 0; i < numbers.size(); ++i) {
        const auto dot = version.find(L'.');
        const auto part = version.substr(0, dot);
        if ((dot == version.npos) != (i + 1 == numbers.size()) || part.empty() || part.size() > 5) return std::nullopt;
        for (const auto digit : part) {
            if (digit < L'0' || digit > L'9') return std::nullopt;
            numbers[i] = numbers[i] * 10 + (digit - L'0');
        }
        version.remove_prefix(part.size() + (dot != version.npos));
    }
    return numbers;
}

std::wstring Hash(const std::vector<BYTE>& data) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) winrt::throw_hresult(E_FAIL);
    std::array<BYTE, 32> digest{};
    const auto status = BCryptHash(algorithm, nullptr, 0, const_cast<BYTE*>(data.data()),
        static_cast<ULONG>(data.size()), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) winrt::throw_hresult(E_FAIL);
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring text = L"sha256:";
    for (const auto value : digest) {
        text += hex[value >> 4];
        text += hex[value & 15];
    }
    return text;
}

std::wstring PlainNotes(std::wstring_view markdown) {
    std::wstring notes;
    while (!markdown.empty()) {
        const auto newline = markdown.find(L'\n');
        auto line = markdown.substr(0, newline);
        markdown.remove_prefix(line.size() + (newline != markdown.npos));
        const auto heading = line.find_first_not_of(L'#');
        if (heading > 0 && heading < line.size() && line[heading] == L' ') line.remove_prefix(heading + 1);
        if (line.starts_with(L"- ")) {
            notes += L"• ";
            line.remove_prefix(2);
        }
        for (size_t i = 0; i < line.size(); ++i) {
            if (line.substr(i).starts_with(L"**")) ++i;
            else if (line[i] != L'\r') notes += line[i];
        }
        if (newline != markdown.npos) notes += L"\n";
    }
    return notes;
}

std::filesystem::path ModulePath() {
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length == ARRAYSIZE(path)) winrt::throw_last_error();
    return path;
}

}

std::optional<UpdateRelease> CheckForUpdate() {
    using namespace winrt::Windows::Data::Json;
    const auto json = ReadHttps(L"api.github.com",
        L"/repos/heltonfonias/Fonias-Capture-Utility/releases/latest", 1024 * 1024);
    const auto release = JsonObject::Parse(winrt::to_hstring(std::string_view(
        reinterpret_cast<const char*>(json.data()), json.size())));
    const auto tag = release.GetNamedString(L"tag_name");
    if (tag.empty() || tag[0] != L'v' || release.GetNamedBoolean(L"draft", true) ||
        release.GetNamedBoolean(L"prerelease", true)) winrt::throw_hresult(E_INVALIDARG);
    const std::wstring version = std::wstring(tag).substr(1);
    const auto number = ParseVersion(version);
    if (!number) winrt::throw_hresult(E_INVALIDARG);
    if (*number <= *ParseVersion(AppVersion)) return std::nullopt;
    for (const auto& value : release.GetNamedArray(L"assets")) {
        const auto asset = value.GetObject();
        if (asset.GetNamedString(L"name") != InstallerName || asset.GetNamedString(L"state") != L"uploaded") continue;
        const std::wstring digest(asset.GetNamedString(L"digest"));
        const auto bytes = asset.GetNamedNumber(L"size");
        if (digest.size() != 71 || !digest.starts_with(L"sha256:") ||
            digest.find_first_not_of(L"0123456789abcdef", 7) != digest.npos ||
            !(bytes > 0 && bytes <= AssetLimit)) winrt::throw_hresult(E_INVALIDARG);
        const auto body = release.GetNamedString(L"body", L"");
        return UpdateRelease{version, PlainNotes(std::wstring_view(body).substr(0, 6000)),
            digest, static_cast<uint32_t>(bytes)};
    }
    winrt::throw_hresult(E_FAIL);
}

std::filesystem::path DownloadUpdate(const UpdateRelease& release) {
    const auto url = std::wstring(ReleasePath) + L"/download/v" + release.version + L"/" + InstallerName;
    const auto data = ReadHttps(L"github.com", url.c_str(), release.bytes);
    if (data.size() != release.bytes || Hash(data) != release.digest) winrt::throw_hresult(TRUST_E_BAD_DIGEST);
    GUID id{};
    winrt::check_hresult(CoCreateGuid(&id));
    wchar_t suffix[40]{};
    StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
    const auto folder = std::filesystem::temp_directory_path() / (std::wstring(L"FoniasUpdate-") + suffix);
    if (!std::filesystem::create_directory(folder)) winrt::throw_hresult(E_FAIL);
    const auto installer = folder / InstallerName;
    std::ofstream file(installer, std::ios::binary);
    file.write(reinterpret_cast<const char*>(data.data()), data.size());
    file.close();
    if (!file) {
        DiscardUpdate(installer);
        winrt::throw_hresult(E_FAIL);
    }
    return installer;
}

bool ApplyUpdate(const std::filesystem::path& installer) {
    const auto app = ModulePath();
    const auto launcher = app.parent_path() / L"camera" / AppVersion / L"FoniasUpdate.exe";
    HANDLE appHandle{};
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &appHandle, SYNCHRONIZE,
        TRUE, 0)) return false;
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<BYTE> attributes(bytes);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    const BOOL initialized = InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &bytes);
    PROCESS_INFORMATION process{};
    BOOL launched{};
    if (initialized && UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        &appHandle, sizeof(appHandle), nullptr, nullptr)) {
        auto args = L"\"" + launcher.wstring() + L"\" " + std::to_wstring(reinterpret_cast<uintptr_t>(appHandle)) +
            L" \"" + app.wstring() + L"\" \"" + installer.wstring() + L"\"";
        launched = CreateProcessW(launcher.c_str(), args.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
            nullptr, launcher.parent_path().c_str(), &start.StartupInfo, &process);
    }
    if (initialized) DeleteProcThreadAttributeList(start.lpAttributeList);
    CloseHandle(appHandle);
    if (launched) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    return launched != FALSE;
}

void DiscardUpdate(const std::filesystem::path& installer) {
    std::error_code error;
    std::filesystem::remove(installer, error);
    std::filesystem::remove(installer.parent_path(), error);
}

}
