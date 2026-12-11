#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include "video.h"

#include <filesystem>
#include <string>

namespace {

HRESULT InvokeRegistration(const std::filesystem::path& module, bool remove) {
    const HMODULE dll = LoadLibraryExW(module.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    using Register = HRESULT (STDAPICALLTYPE*)();
    const auto entry = reinterpret_cast<Register>(GetProcAddress(dll, remove ? "DllUnregisterServer" : "DllRegisterServer"));
    const HRESULT result = entry ? entry() : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(dll);
    return result;
}

HRESULT Install(const std::filesystem::path& folder, const std::filesystem::path& module) {
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return HRESULT_FROM_WIN32(GetLastError());
    const auto source = std::filesystem::path(executable).parent_path() / fonias::FilterDll;
    if (source == module) return InvokeRegistration(module, false);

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
    return InvokeRegistration(module, false);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
    const bool remove = wcscmp(command, L"/uninstall") == 0;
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
            remove ? L"/uninstall" : nullptr, nullptr, SW_SHOWNORMAL));
        return started > 32 ? 0 : 1;
    }

    PWSTR programFiles{};
    HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &programFiles);
    if (SUCCEEDED(result)) {
        const auto folder = std::filesystem::path(programFiles) / L"Fonias Capture Utility";
        const auto module = folder / fonias::FilterDll;
        if (remove) {
            result = InvokeRegistration(module, true);
            if (SUCCEEDED(result) && !DeleteFileW(module.c_str())) result = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(result)) RemoveDirectoryW(folder.c_str());
        } else {
            result = Install(folder, module);
        }
    }
    CoTaskMemFree(programFiles);

    if (SUCCEEDED(result)) {
        MessageBoxW(nullptr, remove ? L"The Fonias virtual cameras have been removed."
            : L"Fonias Camera and Fonias Second PC are installed. Reopen any app that already listed your cameras.",
            L"Fonias Camera Setup", MB_OK | MB_ICONINFORMATION);
    } else {
        wchar_t message[240];
        swprintf_s(message, L"Camera setup failed (0x%08lX). Close apps using the Fonias cameras and keep the setup EXE and camera DLL in the same folder.",
            static_cast<unsigned long>(result));
        MessageBoxW(nullptr, message, L"Fonias Camera Setup", MB_OK | MB_ICONERROR);
    }
    return SUCCEEDED(result) ? 0 : 1;
}
