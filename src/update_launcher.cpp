#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <filesystem>
#include <memory>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count{};
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
    if (!args || count != 4) return 1;
    wchar_t* end{};
    const auto raw = _wcstoui64(args.get()[1], &end, 10);
    if (!raw || *end) return 1;
    const auto appHandle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(raw));
    const std::filesystem::path app(args.get()[2]), installer(args.get()[3]);
    const DWORD closed = WaitForSingleObject(appHandle, 60000);
    CloseHandle(appHandle);
    if (closed != WAIT_OBJECT_0) return 1;

    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    launch.lpFile = installer.c_str();
    launch.lpParameters = L"/SILENT /SP- /NORESTART /NOCLOSEAPPLICATIONS";
    launch.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&launch) && launch.hProcess) {
        WaitForSingleObject(launch.hProcess, INFINITE);
        CloseHandle(launch.hProcess);
    }
    std::error_code error;
    std::filesystem::remove(installer, error);
    std::filesystem::remove(installer.parent_path(), error);
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", app.c_str(), nullptr,
        app.parent_path().c_str(), SW_SHOWNORMAL)) > 32 ? 0 : 1;
}
