#pragma once

#include "cameras.h"

namespace fonias {

enum class CameraChange : DWORD { Install, Add, Rename, Remove };

struct SetupRequest {
    CameraChange change{};
    Channel channel{};
    wchar_t name[MaxCameraName + 1]{};
};

inline constexpr wchar_t SetupPipePrefix[] = LR"(\\.\pipe\FoniasCaptureUtility.Setup.)";

// Owned by the controller. Closing the connection also ends the elevated helper.
class SetupSession {
public:
    SetupSession() = default;
    ~SetupSession();
    SetupSession(const SetupSession&) = delete;
    SetupSession& operator=(const SetupSession&) = delete;
    HRESULT Run(HWND owner, const SetupRequest& request);

private:
    HRESULT Open(HWND owner);
    void Close();
    HANDLE pipe_{INVALID_HANDLE_VALUE};
    HANDLE helper_{};
};

}
