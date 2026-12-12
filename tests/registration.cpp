#include "cameras.h"

#include <dshow.h>
#include <wrl/client.h>

#include <iostream>
#include <stdexcept>

using namespace fonias;
using Microsoft::WRL::ComPtr;

namespace {

void Expect(bool condition, const char* step) {
    if (!condition) throw std::runtime_error(step);
}

void Test(HMODULE driver) {
    const auto setup = reinterpret_cast<HRESULT (STDAPICALLTYPE*)(DWORD)>(GetProcAddress(driver, "FoniasRegisterCameras"));
    const auto rename = reinterpret_cast<HRESULT (STDAPICALLTYPE*)(DWORD, const wchar_t*)>(GetProcAddress(driver, "FoniasRenameCamera"));
    const auto change = reinterpret_cast<HRESULT (STDAPICALLTYPE*)(DWORD, BOOL)>(GetProcAddress(driver, "FoniasChangeCamera"));
    Expect(setup && rename && change, "Find camera management exports");
    Expect(SUCCEEDED(setup(DefaultCameraCount)) && RegisteredCameraSlots().to_ulong() == 3, "Install two default cameras");
    Expect(SUCCEEDED(change(2, TRUE)), "Add a third camera");
    Expect(SUCCEEDED(rename(1, L"Keep this camera")), "Rename the camera that will remain");

    CameraSettings settings;
    settings.enabled = true;
    settings.input = L"test input";
    Expect(SUCCEEDED(SaveCameraSettings(0, settings)) && SUCCEEDED(SaveCameraSettings(1, settings)), "Save camera settings");
    Expect(SUCCEEDED(change(0, FALSE)) && SUCCEEDED(change(2, FALSE)), "Remove cameras around a surviving camera");
    Expect(RegisteredCameraSlots().to_ulong() == 2, "Keep the surviving camera on its original slot");
    Expect(SUCCEEDED(setup(DefaultCameraCount)) && RegisteredCameraSlots().to_ulong() == 2, "Keep removals during driver registration");
    Expect(ReadCameraName(1) == L"Keep this camera" && ReadCameraSettings(1).input == settings.input &&
        ReadCameraSettings(1).enabled, "Preserve the surviving name and settings");

    Expect(SUCCEEDED(change(0, TRUE)) && ReadCameraSettings(0).input.empty() &&
        !ReadCameraSettings(0).enabled && ReadCameraName(0) == CameraNames[0], "Give a reused slot fresh settings");
    Expect(rename(0, L"keep this camera") == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS), "Reject duplicate camera names");
    Expect(SUCCEEDED(change(0, FALSE)), "Remove the re-added camera");
    Expect(change(1, FALSE) == HRESULT_FROM_WIN32(ERROR_INVALID_STATE), "Protect the last remaining camera");
    Expect(SUCCEEDED(setup(DefaultCameraCount)) && RegisteredCameraSlots().to_ulong() == 2 &&
        InstalledProtocol() == CameraProtocol, "Keep a single camera during driver registration");
    Expect(SUCCEEDED(change(0, TRUE)) && RegisteredCameraSlots().to_ulong() == 3, "Add another camera again");
}

}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 1;
    HKEY machine{}, classes{}, user{};
    const auto key = L"Software\\FoniasRegistrationTest-" + std::to_wstring(GetCurrentProcessId());
    const auto create = [](HKEY root, const std::wstring& path, HKEY* target) {
        return RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, target, nullptr);
    };
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComPtr<IFilterMapper2> mapper;
    HMODULE driver{};
    int code = 1;
    try {
        Expect(SUCCEEDED(com) &&
            SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mapper))),
            "Load the DirectShow mapper before redirecting registry writes");
        driver = LoadLibraryW(argv[1]);
        Expect(driver != nullptr, "Load the test driver");
        Expect(create(HKEY_CURRENT_USER, key + L"\\Machine", &machine) == ERROR_SUCCESS &&
            create(machine, L"SOFTWARE\\Classes", &classes) == ERROR_SUCCESS &&
            create(HKEY_CURRENT_USER, key + L"\\User", &user) == ERROR_SUCCESS, "Create isolated registry keys");
        Expect(RegOverridePredefKey(HKEY_LOCAL_MACHINE, machine) == ERROR_SUCCESS &&
            RegOverridePredefKey(HKEY_CLASSES_ROOT, classes) == ERROR_SUCCESS &&
            RegOverridePredefKey(HKEY_CURRENT_USER, user) == ERROR_SUCCESS, "Redirect registry writes");
        Test(driver);
        code = 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
    RegOverridePredefKey(HKEY_CLASSES_ROOT, nullptr);
    RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
    if (user) RegCloseKey(user);
    if (classes) RegCloseKey(classes);
    if (machine) RegCloseKey(machine);
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    mapper.Reset();
    if (driver) FreeLibrary(driver);
    if (SUCCEEDED(com)) CoUninitialize();
    return code;
}
