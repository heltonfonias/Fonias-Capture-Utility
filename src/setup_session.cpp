#include "setup_session.h"

#include <objbase.h>
#include <shellapi.h>
#include <sddl.h>

namespace fonias {
namespace {

HRESULT Complete(HANDLE pipe, OVERLAPPED& operation, BOOL finished, DWORD& transferred, bool connect = false) {
    if (finished) return S_OK;
    const DWORD error = GetLastError();
    if (connect && error == ERROR_PIPE_CONNECTED) return S_OK;
    if (error != ERROR_IO_PENDING) return HRESULT_FROM_WIN32(error);
    if (GetOverlappedResultEx(pipe, &operation, &transferred, 10000, FALSE)) return S_OK;
    const HRESULT result = HRESULT_FROM_WIN32(GetLastError());
    CancelIoEx(pipe, &operation);
    GetOverlappedResult(pipe, &operation, &transferred, TRUE);
    return result;
}

}

SetupSession::~SetupSession() { Close(); }

void SetupSession::Close() {
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
    if (helper_) CloseHandle(helper_);
    pipe_ = INVALID_HANDLE_VALUE;
    helper_ = nullptr;
}

HRESULT SetupSession::Open(HWND owner) {
    GUID id{};
    const auto guid = CoCreateGuid(&id);
    if (FAILED(guid)) return guid;
    wchar_t suffix[40]{};
    StringFromGUID2(id, suffix, ARRAYSIZE(suffix));
    const std::wstring path = std::wstring(SetupPipePrefix) + suffix;

    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;BA)(A;;GA;;;SY)(A;;GA;;;OW)",
        SDDL_REVISION_1, &descriptor, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
    SECURITY_ATTRIBUTES access{sizeof(access), descriptor, FALSE};
    pipe_ = CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 512, 512, 0, &access);
    const DWORD pipeError = GetLastError();
    LocalFree(descriptor);
    if (pipe_ == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(pipeError);

    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return HRESULT_FROM_WIN32(GetLastError());
    const auto setup = std::filesystem::path(executable).parent_path() / L"FoniasCameraSetup.exe";
    const auto parameters = L"/session " + std::to_wstring(GetCurrentProcessId()) + L" " + suffix;
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    launch.hwnd = owner;
    launch.lpVerb = L"runas";
    launch.lpFile = setup.c_str();
    launch.lpParameters = parameters.c_str();
    launch.nShow = SW_HIDE;
    if (!ShellExecuteExW(&launch)) return HRESULT_FROM_WIN32(GetLastError());
    helper_ = launch.hProcess;
    if (!helper_) return E_FAIL;

    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return HRESULT_FROM_WIN32(GetLastError());
    DWORD transferred{};
    const auto connected = ConnectNamedPipe(pipe_, &operation);
    const auto result = Complete(pipe_, operation, connected, transferred, true);
    CloseHandle(operation.hEvent);
    if (FAILED(result)) return result;
    ULONG client{};
    return GetNamedPipeClientProcessId(pipe_, &client) && client == GetProcessId(helper_) ? S_OK : E_ACCESSDENIED;
}

HRESULT SetupSession::Run(HWND owner, const SetupRequest& request) {
    if (!helper_ || WaitForSingleObject(helper_, 0) != WAIT_TIMEOUT) {
        Close();
        const HRESULT opened = Open(owner);
        if (FAILED(opened)) {
            Close();
            return opened;
        }
    }
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return HRESULT_FROM_WIN32(GetLastError());
    DWORD bytes{};
    const BOOL sent = WriteFile(pipe_, &request, sizeof(request), &bytes, &operation);
    HRESULT result = Complete(pipe_, operation, sent, bytes);
    HRESULT reply{};
    if (SUCCEEDED(result) && bytes == sizeof(request)) {
        ResetEvent(operation.hEvent);
        operation.Internal = operation.InternalHigh = 0;
        const BOOL read = ReadFile(pipe_, &reply, sizeof(reply), &bytes, &operation);
        result = Complete(pipe_, operation, read, bytes);
    } else if (SUCCEEDED(result)) {
        result = E_FAIL;
    }
    CloseHandle(operation.hEvent);
    if (SUCCEEDED(result) && bytes == sizeof(reply)) return reply;
    Close();
    return FAILED(result) ? result : E_FAIL;
}

}
