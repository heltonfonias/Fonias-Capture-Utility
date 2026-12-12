#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include "setup_session.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

namespace {

using namespace fonias;

struct SetupOptions {
    bool remove{};
    bool rename{};
    Channel channel{};
    std::wstring name;
    unsigned count{DefaultCameraCount};
    DWORD controller{};
    std::wstring pipe;
    Language language{ReadLanguage()};
};

std::optional<unsigned> Number(const wchar_t* text, unsigned limit) {
    wchar_t* end{};
    const auto value = wcstoul(text, &end, 10);
    if (end == text || *end || value > limit) return std::nullopt;
    return static_cast<unsigned>(value);
}

bool ParseOptions(SetupOptions& options) {
    int count{};
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
    if (!argv || count < 1) return false;
    auto** args = argv.get();
    if (count == 4 && wcscmp(args[1], L"/session") == 0) {
        const auto pid = Number(args[2], MAXDWORD);
        GUID id{};
        wchar_t canonical[40]{};
        if (!pid || !*pid || wcslen(args[3]) != 38 || FAILED(CLSIDFromString(args[3], &id)) ||
            !StringFromGUID2(id, canonical, ARRAYSIZE(canonical)) || wcscmp(args[3], canonical)) return false;
        options.controller = *pid;
        options.pipe = std::wstring(SetupPipePrefix) + args[3];
        return true;
    }
    if (count >= 3 && wcscmp(args[count - 2], L"/lang") == 0) {
        const auto language = Number(args[count - 1], static_cast<unsigned>(Language::Count) - 1);
        if (!language) return false;
        options.language = ParseLanguage(*language);
        count -= 2;
    }
    if (count == 1) return true;
    if (count == 2 && wcscmp(args[1], L"/uninstall") == 0) {
        options.remove = true;
        return true;
    }
    if (count == 3 && wcscmp(args[1], L"/count") == 0) {
        const auto requested = Number(args[2], MaxCameraCount);
        if (!requested || *requested < DefaultCameraCount) return false;
        options.count = *requested;
        return true;
    }
    if (count == 4 && wcscmp(args[1], L"/rename") == 0) {
        const auto slot = Number(args[2], MaxCameraCount);
        if (!slot || !*slot || !ValidCameraName(args[3])) return false;
        options.rename = true;
        options.channel = *slot - 1;
        options.name = args[3];
        return true;
    }
    return false;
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

HRESULT ApplyChange(const SetupRequest& request) {
    switch (request.change) {
    case CameraChange::Install: case CameraChange::Add: case CameraChange::Rename: case CameraChange::Remove:
        break;
    default:
        return E_INVALIDARG;
    }
    if (request.channel >= MaxCameraCount || request.name[MaxCameraName]) return E_INVALIDARG;

    const auto module = InstalledDriverModule();
    if (module.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    if (request.change == CameraChange::Install) return InvokeRegistration(module, DefaultCameraCount);
    if (request.change == CameraChange::Rename) return InvokeRename(module, request.channel, request.name);
    const HMODULE dll = LoadLibraryExW(module.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    if (!dll) return HRESULT_FROM_WIN32(GetLastError());
    using Change = HRESULT (STDAPICALLTYPE*)(DWORD, BOOL);
    const auto entry = reinterpret_cast<Change>(GetProcAddress(dll, "FoniasChangeCamera"));
    const HRESULT result = entry ? entry(request.channel, request.change == CameraChange::Add) :
        HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(dll);
    return result;
}

int Serve(const SetupOptions& options) {
    const HANDLE pipe = CreateFileW(options.pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return 1;
    ULONG server{};
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!GetNamedPipeServerProcessId(pipe, &server) || server != options.controller ||
        !SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        CloseHandle(pipe);
        return 1;
    }
    SetupRequest request{};
    DWORD bytes{};
    while (ReadFile(pipe, &request, sizeof(request), &bytes, nullptr) && bytes == sizeof(request)) {
        const HANDLE mutex = CreateMutexW(nullptr, FALSE, SetupMutex);
        auto result = mutex ? HRESULT_FROM_WIN32(ERROR_BUSY) : HRESULT_FROM_WIN32(GetLastError());
        if (mutex) {
            const auto locked = WaitForSingleObject(mutex, 0);
            if (locked == WAIT_OBJECT_0 || locked == WAIT_ABANDONED) {
                try {
                    result = ApplyChange(request);
                } catch (const std::bad_alloc&) {
                    result = E_OUTOFMEMORY;
                }
                ReleaseMutex(mutex);
            }
            CloseHandle(mutex);
        }
        if (!WriteFile(pipe, &result, sizeof(result), &bytes, nullptr) || bytes != sizeof(result)) break;
    }
    CloseHandle(pipe);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
    SetupOptions options;
    if (!ParseOptions(options)) return 1;
    SelectLanguage(options.language);
    BOOL elevated{};
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID administrators{};
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
        0, 0, 0, 0, 0, 0, &administrators)) {
        CheckTokenMembership(nullptr, administrators, &elevated);
        FreeSid(administrators);
    }
    if (options.controller) return elevated ? Serve(options) : 1;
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
        MessageBoxW(nullptr, Tr(Msg::SetupRunning), Tr(Msg::SetupTitle), MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    PWSTR programFiles{};
    HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &programFiles);
    if (SUCCEEDED(result)) {
        const auto folder = std::filesystem::path(programFiles) / L"Fonias Capture Utility";
        const auto installed = InstalledDriverModule();
        const auto module = installed.empty() ? folder / fonias::FilterDll : installed;
        if (options.remove) {
            result = InvokeRegistration(module, 0);
            if (SUCCEEDED(result) && !DeleteFileW(module.c_str())) result = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(result)) RemoveDirectoryW(folder.c_str());
        } else if (options.rename) {
            result = InvokeRename(module, options.channel, options.name);
        } else if (!installed.empty()) {
            result = InvokeRegistration(module, options.count);
        } else {
            result = Install(folder, module, options.count);
        }
    }
    CoTaskMemFree(programFiles);

    if (SUCCEEDED(result)) {
        MessageBoxW(nullptr, Tr(options.rename ? Msg::NameSaved : options.remove ? Msg::CamerasRemoved : Msg::CamerasReady),
            Tr(Msg::SetupTitle), MB_OK | MB_ICONINFORMATION);
    } else if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        MessageBoxW(nullptr, Tr(Msg::NameExists), Tr(Msg::SetupTitle), MB_OK | MB_ICONINFORMATION);
    } else {
        wchar_t message[240];
        swprintf_s(message, Tr(Msg::SetupFailed), static_cast<unsigned long>(result));
        MessageBoxW(nullptr, message, Tr(Msg::SetupTitle), MB_OK | MB_ICONERROR);
    }
    ReleaseMutex(installer);
    CloseHandle(installer);
    return SUCCEEDED(result) ? 0 : 1;
}
