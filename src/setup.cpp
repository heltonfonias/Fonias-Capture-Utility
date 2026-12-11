#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include "cameras.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

constexpr wchar_t SetupTitle[] = L"Fonias Capture Utility Setup";

std::filesystem::path InstalledDriverModule() {
    wchar_t module[MAX_PATH]{};
    DWORD bytes = sizeof(module);
    const LONG status = RegGetValueW(HKEY_LOCAL_MACHINE, fonias::SettingsKey, L"DriverModule", RRF_RT_REG_SZ,
        nullptr, module, &bytes);
    if (status != ERROR_SUCCESS) return {};
    return module;
}

HRESULT InvokeRegistration(const std::filesystem::path& module, unsigned count) {
    const HMODULE dll = LoadLibraryExW(module.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    HRESULT result = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (!count) {
        using Unregister = HRESULT (STDAPICALLTYPE*)();
        const auto entry = reinterpret_cast<Unregister>(GetProcAddress(dll, "DllUnregisterServer"));
        if (entry) result = entry();
    } else {
        using Register = HRESULT (STDAPICALLTYPE*)(DWORD);
        const auto entry = reinterpret_cast<Register>(GetProcAddress(dll, "FoniasRegisterCameras"));
        if (entry) result = entry(count);
    }
    FreeLibrary(dll);
    return result;
}

HRESULT InvokeRename(const std::filesystem::path& module, fonias::Channel channel, const std::wstring& name) {
    const HMODULE dll = LoadLibraryExW(module.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    using Rename = HRESULT (STDAPICALLTYPE*)(DWORD, const wchar_t*);
    const auto entry = reinterpret_cast<Rename>(GetProcAddress(dll, "FoniasRenameCamera"));
    const HRESULT result = entry ? entry(channel, name.c_str()) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(dll);
    return result;
}

bool Identical(const std::filesystem::path& first, const std::filesystem::path& second) {
    std::ifstream a(first, std::ios::binary);
    std::ifstream b(second, std::ios::binary);
    if (!a || !b) return false;
    return std::ranges::equal(std::istreambuf_iterator<char>(a), std::istreambuf_iterator<char>(),
        std::istreambuf_iterator<char>(b), std::istreambuf_iterator<char>());
}

HRESULT Install(const std::filesystem::path& folder, const std::filesystem::path& module, unsigned count) {
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return HRESULT_FROM_WIN32(GetLastError());
    const auto source = std::filesystem::path(executable).parent_path() / fonias::FilterDll;
    if (source == module || Identical(source, module)) return InvokeRegistration(module, count);

    if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    const auto staging = folder / L"FoniasVirtualCamera.install.dll";
    if (!CopyFileW(source.c_str(), staging.c_str(), FALSE)) return HRESULT_FROM_WIN32(GetLastError());
    if (!MoveFileExW(staging.c_str(), module.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const HRESULT result = HRESULT_FROM_WIN32(GetLastError());
        DeleteFileW(staging.c_str());
        return result;
    }
    return InvokeRegistration(module, count);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
    const bool remove = wcscmp(command, L"/uninstall") == 0;
    const bool rename = wcsncmp(command, L"/rename ", 8) == 0;
    fonias::Channel channel{};
    std::wstring name;
    unsigned count = fonias::DefaultCameraCount;
    if (rename) {
        int argc{};
        auto** args = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!args) return 1;
        wchar_t* end{};
        const auto slot = argc == 4 ? wcstoul(args[2], &end, 10) : 0;
        if (slot >= 1 && slot <= fonias::MaxCameraCount && end && !*end) name = args[3];
        LocalFree(args);
        if (!fonias::ValidCameraName(name)) return 1;
        channel = slot - 1;
    } else if (wcsncmp(command, L"/count ", 7) == 0) {
        wchar_t* end{};
        const auto requested = wcstoul(command + 7, &end, 10);
        if (*end || requested < fonias::DefaultCameraCount || requested > fonias::MaxCameraCount) return 1;
        count = requested;
    } else if (*command && !remove) {
        return 1;
    }
    BOOL elevated{};
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID administrators{};
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
        0, 0, 0, 0, 0, 0, &administrators)) {
        CheckTokenMembership(nullptr, administrators, &elevated);
        FreeSid(administrators);
    }
    if (!elevated) {
        wchar_t executable[32768];
        const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
        if (!length || length == ARRAYSIZE(executable)) return 1;
        const auto started = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"runas", executable,
            command, nullptr, SW_SHOWNORMAL));
        return started > 32 ? 0 : 1;
    }

    const HANDLE installer = CreateMutexW(nullptr, FALSE, fonias::SetupMutex);
    if (!installer) return 1;
    const DWORD acquired = WaitForSingleObject(installer, 0);
    if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
        CloseHandle(installer);
        MessageBoxW(nullptr, L"The camera setup is already running.", SetupTitle, MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    PWSTR programFiles{};
    HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &programFiles);
    if (SUCCEEDED(result)) {
        const auto folder = std::filesystem::path(programFiles) / L"Fonias Capture Utility";
        const auto installed = InstalledDriverModule();
        const auto module = installed.empty() ? folder / fonias::FilterDll : installed;
        if (remove) {
            result = InvokeRegistration(module, 0);
            if (SUCCEEDED(result) && !DeleteFileW(module.c_str())) result = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(result)) RemoveDirectoryW(folder.c_str());
        } else if (rename) {
            result = InvokeRename(module, channel, name);
        } else if (!installed.empty()) {
            result = InvokeRegistration(module, count);
        } else {
            result = Install(folder, module, count);
        }
    }
    CoTaskMemFree(programFiles);

    if (SUCCEEDED(result)) {
        MessageBoxW(nullptr, rename ? L"Camera name saved. Reopen the camera picker in OBS, Meet, or other apps."
            : remove ? L"The Fonias virtual cameras have been removed."
            : L"Your Fonias virtual cameras are ready. Reopen any app that already listed your cameras.",
            SetupTitle, MB_OK | MB_ICONINFORMATION);
    } else if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        MessageBoxW(nullptr, L"Another virtual camera already uses that name.", SetupTitle, MB_OK | MB_ICONINFORMATION);
    } else {
        wchar_t message[240];
        swprintf_s(message, L"Camera setup failed (0x%08lX). Run the Fonias Capture Utility installer again to repair the camera files.",
            static_cast<unsigned long>(result));
        MessageBoxW(nullptr, message, SetupTitle, MB_OK | MB_ICONERROR);
    }
    ReleaseMutex(installer);
    CloseHandle(installer);
    return SUCCEEDED(result) ? 0 : 1;
}
