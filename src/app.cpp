#include "capture.h"
#include "audio.h"
#include "preview.h"
#include "workspace_theme.h"
#include "setup_session.h"
#include "update.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <roapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <future>
#include <memory>
#include <map>
#include <tuple>

using namespace fonias;
using namespace fonias::theme;

namespace {

constexpr wchar_t WindowClass[] = L"FoniasCaptureUtility.Window";
constexpr UINT TrayMessage = WM_APP + 1;
constexpr UINT TrayIconId = 1;
enum ControlId { AddCamera = 101, Refresh, Setup, RunFeed, SourceChoice, ResolutionChoice, RateChoice, FormatChoice,
    Rename, TogglePreview, ToggleStartup, NavOverview = 113, NavSources, NavCameras, NavSettings,
    ToggleTray, TrayOpen, TrayExit, LanguageChoice, PreviousOutputs = 122, NextOutputs,
    CheckUpdate, Fullscreen, AudioChoice, ToggleMute, Volume, PlayerBackground, AudioNotice, ToggleGame,
    OutputButton = 200, RemoveButton = 230 };
enum Font { Title, Heading, Body, Small, Strong, ChineseBody };
enum class Page { Overview, Sources, Cameras, Settings };

struct PageLabel {
    Msg name;
    Msg description;
    int icon;
};

constexpr PageLabel Pages[] = {
    {Msg::Overview, Msg::OverviewHint, BRAND_WINDOW},
    {Msg::Sources, Msg::SourcesHint, BRAND_SOURCES},
    {Msg::Cameras, Msg::CamerasHint, BRAND_VIRTUAL_CAMERA},
    {Msg::Settings, Msg::SettingsHint, BRAND_SETTINGS},
};

template<typename... Args>
std::wstring Display(Msg message, Args... args) {
    wchar_t text[256]{};
    swprintf_s(text, Tr(message), args...);
    return text;
}

struct Feed {
    explicit Feed(Channel channel) : channel(channel), route(channel), saved(ReadCameraSettings(channel)),
        monitor(ReadMonitorSettings(channel)), name(ReadCameraName(channel)), resumePending(saved.enabled) {}
    Channel channel;
    OutputRoute route;
    CameraSettings saved;
    MonitorSettings monitor;
    std::wstring name;
    std::shared_ptr<Capture> capture;
    HRESULT error{S_OK};
    bool resumePending;
    CaptureStatus shown{};
};

struct ModeScan {
    std::wstring input;
    std::vector<VideoMode> modes;
    HRESULT result{S_OK};
};

struct InputSession {
    std::wstring input;
    std::shared_ptr<Capture> capture;
};

struct Badge { const wchar_t* label; COLORREF color; };

Badge StatusBadge(CaptureState state) {
    switch (state) {
    case CaptureState::Live: return {Tr(Msg::Live), Live};
    case CaptureState::Opening: return {Tr(Msg::Opening), Warning};
    case CaptureState::Waiting: return {Tr(Msg::Retrying), Warning};
    case CaptureState::Stopping: return {Tr(Msg::Stopping), Muted};
    default: return {Tr(Msg::Inactive), Muted};
    }
}

void Fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Rounded(HDC dc, RECT rect, int radius, COLORREF fill, COLORREF border) {
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, border);
    SetDCBrushColor(dc, fill);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, brush);
    SelectObject(dc, pen);
}

void Dot(HDC dc, int x, int y, int size, COLORREF color) {
    Rounded(dc, {x, y, x + size, y + size}, size, color, color);
}

std::wstring SizeText(Size size) {
    return std::to_wstring(size.width) + L" × " + std::to_wstring(size.height);
}

std::wstring RateText(double fps) {
    wchar_t text[32];
    swprintf_s(text, L"%.2f", fps);
    std::wstring value(text);
    while (value.ends_with(L'0')) value.pop_back();
    if (value.ends_with(L'.')) value.pop_back();
    if (CurrentLanguage() == Language::PortugueseBrazil || CurrentLanguage() == Language::Spanish) {
        std::ranges::replace(value, L'.', L',');
    }
    return Display(Msg::RateFormat, value.c_str());
}

VideoMode ClosestMode(const std::vector<VideoMode>& modes, VideoMode preferred) {
    const auto score = [&](VideoMode mode) {
        return std::tuple{std::abs(mode.size.width - preferred.size.width) + std::abs(mode.size.height - preferred.size.height),
            std::abs(FramesPerSecond(mode) - FramesPerSecond(preferred))};
    };
    return *std::ranges::min_element(modes, {}, score);
}

struct RenameRequest { std::wstring name; HFONT font; };

INT_PTR CALLBACK RenameDialog(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        auto* request = reinterpret_cast<RenameRequest*>(lparam);
        SetWindowLongPtrW(hwnd, DWLP_USER, lparam);
        SetWindowTextW(hwnd, Tr(Msg::RenameTitle));
        SetDlgItemTextW(hwnd, 104, Tr(Msg::RenameHint));
        SetDlgItemTextW(hwnd, IDOK, Tr(Msg::SaveName));
        SetDlgItemTextW(hwnd, IDCANCEL, Tr(Msg::Cancel));
        for (HWND child = GetWindow(hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(request->font), TRUE);
        }
        SetDlgItemTextW(hwnd, 103, request->name.c_str());
        SendDlgItemMessageW(hwnd, 103, EM_LIMITTEXT, MaxCameraName, 0);
        SendDlgItemMessageW(hwnd, 103, EM_SETSEL, 0, -1);
        SendMessageW(hwnd, DM_SETDEFID, IDOK, 0);
        return TRUE;
    }
    if (message == WM_CTLCOLORDLG || message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT) {
        auto dc = reinterpret_cast<HDC>(wparam);
        const auto color = message == WM_CTLCOLOREDIT ? Field : Panel;
        SetBkColor(dc, color);
        SetTextColor(dc, Foreground);
        SetDCBrushColor(dc, color);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    if (message == WM_DRAWITEM) {
        const auto& button = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        auto rect = button.rcItem;
        Fill(button.hDC, rect, Panel);
        const bool save = button.CtlID == IDOK;
        if (save) GradientButton(button.hDC, rect, 8);
        else Rounded(button.hDC, rect, 8, Field, Border);
        wchar_t caption[40];
        GetWindowTextW(button.hwndItem, caption, ARRAYSIZE(caption));
        const auto font = reinterpret_cast<HFONT>(SendMessageW(button.hwndItem, WM_GETFONT, 0, 0));
        const auto old = font ? SelectObject(button.hDC, font) : nullptr;
        SetBkMode(button.hDC, TRANSPARENT);
        SetTextColor(button.hDC, save ? Preview : Foreground);
        DrawTextW(button.hDC, caption, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (old) SelectObject(button.hDC, old);
        if (button.itemState & ODS_FOCUS) {
            InflateRect(&rect, -4, -4);
            DrawFocusRect(button.hDC, &rect);
        }
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wparam) == IDOK) {
        wchar_t buffer[MaxCameraName + 1]{};
        GetDlgItemTextW(hwnd, 103, buffer, ARRAYSIZE(buffer));
        const std::wstring raw(buffer);
        const auto first = raw.find_first_not_of(L" \t");
        const auto name = first == std::wstring::npos ? L"" : raw.substr(first, raw.find_last_not_of(L" \t") - first + 1);
        if (!ValidCameraName(name)) {
            MessageBoxW(hwnd, Tr(Msg::NameLength), Tr(Msg::RenameTitle), MB_OK | MB_ICONINFORMATION);
            return TRUE;
        }
        reinterpret_cast<RenameRequest*>(GetWindowLongPtrW(hwnd, DWLP_USER))->name = name;
        EndDialog(hwnd, IDOK);
        return TRUE;
    }
    return FALSE;
}

std::wstring ErrorText(HRESULT result) {
    if (result == E_ACCESSDENIED) return Tr(Msg::AccessDenied);
    if (result == HRESULT_FROM_WIN32(ERROR_TIMEOUT)) return Tr(Msg::NoSignal);
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY)) return Tr(Msg::InputClosing);
    wchar_t code[16];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(result));
    return Display(Msg::InputError, code);
}

void SetCaption(HWND control, const wchar_t* caption) {
    wchar_t previous[120];
    GetWindowTextW(control, previous, ARRAYSIZE(previous));
    if (wcscmp(previous, caption) != 0) SetWindowTextW(control, caption);
}

std::wstring ItemText(HWND control, UINT index) {
    const auto count = SendMessageW(control, CB_GETLBTEXTLEN, index, 0);
    if (count < 0) return {};
    std::wstring value(static_cast<size_t>(count) + 1, L'\0');
    SendMessageW(control, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(value.data()));
    value.resize(static_cast<size_t>(count));
    return value;
}

class App {
public:
    explicit App(HINSTANCE instance) : instance_(instance), brand_(instance) {}
    ~App();
    bool Create(int show);
    int Run();

private:
    int S(int units) const { return MulDiv(units, dpi_, 96); }
    Feed& Selected() const { return *feeds_[selected_]; }
    bool Ready() const { return ready_; }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK ComboProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context);
    static LRESULT CALLBACK VolumeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context);
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam);
    HWND Control(const wchar_t* type, const wchar_t* caption, DWORD style, int id);
    HWND Button(const wchar_t* caption, int id) { return Control(WC_BUTTONW, caption, BS_OWNERDRAW | WS_TABSTOP, id); }
    void CreateControls();
    void MakeResources();
    void ChangeLanguage();
    void Layout();
    void ToggleFullscreen();
    void ShowPlayerControls(bool show);
    void UpdateGameButton();
    void RevealPlayerControls();
    void LoadAudioChoice();
    void UpdateMonitor();
    void SetMonitor(MonitorSettings settings);
    void ChangeVolume(int value);
    void Mute();
    void DrawPlayerControls(HDC dc);
    void LayoutOutputs(int left, int right, int top, int bottom, int footer, bool visible);
    void ShowPage(Page page);
    bool ShowSetup() const { return !Ready() && page_ != Page::Sources; }
    bool AddTrayIcon();
    void RemoveTrayIcon();
    void ShowFromTray();
    void TrayEvent(UINT message);
    void BeginExit();
    void RefreshRegistration();
    void LoadDevices();
    void LoadSourceChoice();
    const ModeScan* ModesFor(const std::wstring& input) const;
    bool Connected(const std::wstring& input) const;
    bool AwaitingInput(const Feed& feed) const;
    void QueueModeScan();
    void PollModes();
    void LoadModeChoices(const Size* chosen = nullptr);
    VideoMode DisplayedMode() const;
    void SelectFeed(Channel channel);
    void SaveChoice(int id);
    void Command(int id, int event);
    void LaunchSetup(SetupRequest request);
    void RenameFeed();
    void RemoveFeed(Channel row);
    void UpdateRegistrationControls();
    void CheckUpdates(bool manual);
    void PollUpdates();
    void ShowRelease();
    void UpdateReleaseButton();
    bool SaveFeed(Channel channel, CameraSettings settings);
    void StartFeed(Channel channel, bool restoring);
    void StopFeed();
    CaptureStatus Status(const Feed& feed) const;
    void Tick();
    void TickPreview();
    HANDLE PreviewEvent() const;
    void LayoutVideo();
    void UpdateOverlay();
    void ReleasePreview();
    void UpdateControls();
    void DrawTextLine(HDC dc, RECT rect, Font font, const std::wstring& text, COLORREF color, UINT align = DT_LEFT) const;
    void DrawCombo(HWND hwnd, HDC dc);
    void DrawVolume(HDC dc);
    void DrawControl(const DRAWITEMSTRUCT& item);
    void Paint();
    void Render(HDC dc, RECT client);
    void RenderOverview(HDC dc);
    void RenderSources(HDC dc);
    void RenderCameras(HDC dc);
    void RenderSettings(HDC dc);
    void RenderOutput(HDC dc, bool picker);
    std::wstring FeedDetail(const Feed& feed) const;
    void DrawPreview(HDC dc, CaptureStatus status);

    HINSTANCE instance_;
    BrandAssets brand_;
    HWND hwnd_{}, refresh_{}, add_{}, action_{}, setup_{};
    HWND rename_{}, previewToggle_{}, startupToggle_{}, trayToggle_{}, languagePicker_{};
    HWND previousOutputs_{}, nextOutputs_{};
    HWND update_{};
    HWND fullscreenButton_{}, audioChoice_{}, muteButton_{}, volume_{}, gameButton_{};
    bool gameMode_{GameModeEnabled()};
    AudioMonitor monitor_;
    std::vector<Device> audioInputs_;
    std::wstring matchedAudio_;
    bool audioError_{};
    bool fullscreen_{}, controlsVisible_{};
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    LONG_PTR windowStyle_{};
    RECT playerBar_{}, volumeLabel_{};
    ULONGLONG controlsUntil_{};
    POINT lastMouse_{};
    std::array<HWND, MaxCameraCount> outputButtons_{}, removeButtons_{};
    std::array<HWND, 4> combos_{}, labels_{};
    std::array<HWND, std::size(Pages)> navigation_{};
    SetupSession setupSession_;
    std::future<HRESULT> setupOperation_;
    SetupRequest pendingSetup_{};
    std::future<std::optional<UpdateRelease>> updateCheck_;
    std::future<std::filesystem::path> updateDownload_;
    std::optional<UpdateRelease> updateRelease_;
    Msg updateStatus_{Msg::Version};
    bool manualCheck_{};
    bool offerUpdate_{};
    UINT dpi_{96};
    UINT taskbarCreated_{};
    std::array<HFONT, 6> fonts_{};
    RECT side_{}, main_{}, primary_{}, secondary_{}, previewRect_{};
    std::vector<std::unique_ptr<Feed>> feeds_;
    std::vector<InputSession> sessions_;
    std::vector<Device> devices_;
    std::map<std::wstring, ModeScan> scanned_;
    std::future<ModeScan> scan_;
    std::vector<Size> resolutionChoices_;
    std::vector<VideoMode> rateChoices_;
    std::shared_ptr<Capture> watched_;
    std::shared_ptr<PreviewFrames> frames_;
    std::vector<DWORD> preview_;
    Size previewSize_{};
    Channel selected_{};
    std::bitset<MaxCameraCount> registered_;
    bool ready_{};
    unsigned outputPage_{};
    unsigned outputsPerPage_{1};
    int outputEnd_{};
    HRESULT enumeration_{S_OK};
    ULONGLONG lastRegistryCheck_{};
    ULONGLONG lastDeviceCheck_{};
    bool closing_{};
    bool showPreview_{PreviewEnabled()};
    bool keepInTray_{KeepInTray()};
    bool trayIconVisible_{};
    PreviewRenderer renderer_;
    HWND videoWindow_{}, playerBackground_{}, audioNotice_{};
    bool gpuActive_{};
    ULONGLONG retryRendererAt_{};
    Page page_{Page::Overview};
};

App::~App() {
    for (auto font : fonts_) if (font) DeleteObject(font);
}

bool App::Create(int show) {
    WNDCLASSEXW window{};
    window.style = CS_DBLCLKS;
    window.cbSize = sizeof(window);
    window.lpfnWndProc = WindowProc;
    window.hInstance = instance_;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    window.lpszClassName = WindowClass;
    if (!RegisterClassExW(&window)) return false;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    dpi_ = GetDpiForSystem();
    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT rect{0, 0, S(1280), S(770)};
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, dpi_);
    hwnd_ = CreateWindowExW(0, WindowClass, ProductName, style, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance_, this);
    if (!hwnd_) return false;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    ShowWindow(hwnd_, show);
    UpdateWindow(hwnd_);
    return true;
}

int App::Run() {
    MSG message{};
    for (;;) {
        // Wake for newly published frames, even at 120 Hz. Drain pending input before rendering again.
        if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            const HANDLE frame = PreviewEvent();
            const auto source = frame ? Selected().capture : nullptr;
            if (source != watched_) {
                ReleasePreview();
                if (source) {
                    watched_ = source;
                    frames_ = std::make_shared<PreviewFrames>();
                    watched_->SetPreview(frames_);
                }
            }
            const DWORD result = MsgWaitForMultipleObjectsEx(frame ? 1 : 0, frame ? &frame : nullptr,
                INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) return 1;
            if (frame && result == WAIT_OBJECT_0) TickPreview();
            continue;
        }
        if (message.message == WM_QUIT) break;
        if (message.message == WM_KEYDOWN && page_ == Page::Overview && !closing_) {
            const auto key = message.wParam;
            if (key == VK_F11 || (fullscreen_ && key == VK_ESCAPE)) {
                if (!(message.lParam & (1LL << 30))) ToggleFullscreen();
                continue;
            }
            if (fullscreen_) {
                RevealPlayerControls();
                if (key == 'G') {
                    if (!(message.lParam & (1LL << 30))) Command(ToggleGame, BN_CLICKED);
                    continue;
                }
                if (key == 'M') {
                    if (!(message.lParam & (1LL << 30))) Mute();
                    continue;
                }
                if (!feeds_.empty() && (key == VK_UP || key == VK_DOWN)) {
                    ChangeVolume(Selected().monitor.volume + (key == VK_UP ? 5 : -5));
                    continue;
                }
            }
        }
        if (fullscreen_ && message.message == WM_MOUSEMOVE &&
            (lastMouse_.x != message.pt.x || lastMouse_.y != message.pt.y)) {
            lastMouse_ = message.pt;
            RevealPlayerControls();
        }
        if (fullscreen_ && message.message == WM_MOUSEWHEEL && !feeds_.empty()) {
            RevealPlayerControls();
            ChangeVolume(Selected().monitor.volume + (GET_WHEEL_DELTA_WPARAM(message.wParam) > 0 ? 5 : -5));
            continue;
        }
        if (IsDialogMessageW(hwnd_, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK App::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        app->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->Handle(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK App::ComboProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context) {
    auto& app = *reinterpret_cast<App*>(context);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        app.DrawCombo(hwnd, dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        app.DrawCombo(hwnd, reinterpret_cast<HDC>(wparam));
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    const auto result = DefSubclassProc(hwnd, message, wparam, lparam);
    switch (message) {
    case WM_SETFOCUS: case WM_KILLFOCUS: case CB_SETCURSEL: case WM_ENABLE:
    case WM_KEYDOWN: case WM_MOUSEWHEEL: case WM_LBUTTONUP:
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    }
    return result;
}

LRESULT CALLBACK App::VolumeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context) {
    auto& app = *reinterpret_cast<App*>(context);
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        app.DrawVolume(dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        app.DrawVolume(reinterpret_cast<HDC>(wparam));
        return 0;
    }
    const auto result = DefSubclassProc(hwnd, message, wparam, lparam);
    if (message == WM_ENABLE || message == WM_SETFOCUS || message == WM_KILLFOCUS ||
        message == TBM_SETPOS || message == WM_KEYDOWN || (message == WM_MOUSEMOVE && (wparam & MK_LBUTTON))) {
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    return result;
}

LRESULT App::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbarCreated_ && message == taskbarCreated_) {
        trayIconVisible_ = false;
        if (keepInTray_ && !closing_) AddTrayIcon();
        return 0;
    }
    switch (message) {
    case WM_CREATE:
        CreateControls();
        RefreshRegistration();
        LoadDevices();
        SetTimer(hwnd_, 1, 120, nullptr);
        if (keepInTray_) AddTrayIcon();
        CheckUpdates(false);
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wparam);
        MakeResources();
        const auto* rect = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        if (fullscreen_) break;
        RECT client{0, 0, S(960), S(640)};
        AdjustWindowRectExForDpi(&client, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
        auto& size = reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize;
        size = {client.right - client.left, client.bottom - client.top};
        return 0;
    }
    case WM_SIZE: if (wparam != SIZE_MINIMIZED && add_) Layout(); return 0;
    case WM_LBUTTONDBLCLK: {
        const POINT point{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
        if (page_ == Page::Overview && PtInRect(&previewRect_, point) &&
            !(fullscreen_ && controlsVisible_ && PtInRect(&playerBar_, point))) ToggleFullscreen();
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (fullscreen_) RevealPlayerControls();
        return 0;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lparam) == volume_) {
            if (fullscreen_) RevealPlayerControls();
            ChangeVolume(static_cast<int>(SendMessageW(volume_, TBM_GETPOS, 0, 0)));
        }
        return 0;
    case WM_DISPLAYCHANGE:
        if (fullscreen_) {
            MONITORINFO screen{sizeof(screen)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &screen)) {
                const auto& r = screen.rcMonitor;
                SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER);
            }
        }
        return 0;
    case WM_DEVICECHANGE:
        if (wparam == DBT_DEVNODES_CHANGED) SetTimer(hwnd_, 2, 700, nullptr);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        SetTextColor(dc, Foreground);
        SetBkColor(dc, Panel);
        SetDCBrushColor(dc, Panel);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_PAINT: Paint(); return 0;
    case WM_PRINTCLIENT: {
        RECT client{};
        GetClientRect(hwnd_, &client);
        Render(reinterpret_cast<HDC>(wparam), client);
        return 0;
    }
    case WM_MEASUREITEM: {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
        item.itemHeight = S(35);
        return TRUE;
    }
    case WM_DRAWITEM: DrawControl(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam)); return TRUE;
    case WM_COMMAND: Command(LOWORD(wparam), HIWORD(wparam)); return 0;
    case TrayMessage: TrayEvent(LOWORD(lparam)); return 0;
    case WM_TIMER:
        if (wparam == 2) {
            KillTimer(hwnd_, 2);
            if (!closing_) LoadDevices();
        } else Tick();
        return 0;
    case WM_CLOSE:
        if (fullscreen_) ToggleFullscreen();
        if (!closing_ && keepInTray_ && AddTrayIcon()) {
            ShowWindow(hwnd_, SW_HIDE);
            ReleasePreview();
            Tick();
        } else BeginExit();
        return 0;
    case WM_ENDSESSION:
        if (wparam) BeginExit();
        return 0;
    case WM_DESTROY:
        RemoveTrayIcon();
        KillTimer(hwnd_, 1);
        renderer_.Reset();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

HWND App::Control(const wchar_t* type, const wchar_t* caption, DWORD style, int id) {
    return CreateWindowExW(0, type, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
}

void AddCombo(HWND combo, const std::wstring& text, LPARAM data = 0) {
    const auto item = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    if (item >= 0) SendMessageW(combo, CB_SETITEMDATA, item, data);
}

// DXGI owns the surface. Leave mouse input (including double clicks) to the parent.
LRESULT CALLBACK VideoProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(window, nullptr); return 0;
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

void App::CreateControls() {
    for (unsigned i = 0; i < navigation_.size(); ++i) navigation_[i] = Button(Tr(Pages[i].name), NavOverview + i);
    refresh_ = Button(Tr(Msg::Refresh), Refresh);
    previewToggle_ = Button(showPreview_ ? Tr(Msg::HidePreview) : Tr(Msg::ShowPreview), TogglePreview);
    add_ = Button(Tr(Msg::AddCamera), AddCamera);
    startupToggle_ = Button(StartWithWindows() ? Tr(Msg::On) : Tr(Msg::Off), ToggleStartup);
    trayToggle_ = Button(keepInTray_ ? Tr(Msg::On) : Tr(Msg::Off), ToggleTray);
    const DWORD comboStyle = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP;
    for (unsigned i = 0; i < outputButtons_.size(); ++i) {
        outputButtons_[i] = Button(L"", OutputButton + i);
        removeButtons_[i] = Button(L"", RemoveButton + i);
    }
    previousOutputs_ = Button(Tr(Msg::Previous), PreviousOutputs);
    nextOutputs_ = Button(Tr(Msg::Next), NextOutputs);
    languagePicker_ = Control(WC_COMBOBOXW, L"", comboStyle, LanguageChoice);
    SetWindowSubclass(languagePicker_, ComboProc, 1, reinterpret_cast<DWORD_PTR>(this));
    const wchar_t* labels[] = {Tr(Msg::VideoSource), Tr(Msg::Resolution), Tr(Msg::FrameRate), Tr(Msg::PixelFormat)};
    for (unsigned i = 0; i < labels_.size(); ++i) {
        labels_[i] = Control(WC_STATICW, labels[i], SS_LEFT, 0);
        combos_[i] = Control(WC_COMBOBOXW, L"", comboStyle, SourceChoice + i);
        SetWindowSubclass(combos_[i], ComboProc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    action_ = Button(Tr(Msg::StartCamera), RunFeed);
    rename_ = Button(Tr(Msg::Rename), Rename);
    update_ = Button(Tr(Msg::CheckUpdates), CheckUpdate);
    fullscreenButton_ = Button(Tr(Msg::Fullscreen), Fullscreen);
    gameButton_ = Button(Tr(Msg::GameUnavailable), ToggleGame);
    audioChoice_ = Control(WC_COMBOBOXW, L"", comboStyle, AudioChoice);
    SetWindowSubclass(audioChoice_, ComboProc, 1, reinterpret_cast<DWORD_PTR>(this));
    muteButton_ = Button(Tr(Msg::Listen), ToggleMute);
    volume_ = Control(TRACKBAR_CLASSW, Tr(Msg::Volume), TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, Volume);
    SetWindowSubclass(volume_, VolumeProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SendMessageW(volume_, TBM_SETRANGE, FALSE, MAKELPARAM(0, 100));
    SendMessageW(volume_, TBM_SETPAGESIZE, 0, 5);
    setup_ = Button(Tr(Msg::InstallCameras), Setup);
    // The flip-model surface has its own HWND. Keep the GDI player controls above it.
    playerBackground_ = Control(WC_STATICW, L"", SS_OWNERDRAW | WS_CLIPSIBLINGS | WS_DISABLED, PlayerBackground);
    audioNotice_ = Control(WC_STATICW, L"", SS_OWNERDRAW | WS_CLIPSIBLINGS | WS_DISABLED, AudioNotice);
    videoWindow_ = CreateWindowExW(0, WC_STATICW, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_DISABLED,
        0, 0, 0, 0, hwnd_, nullptr, instance_, nullptr);
    SetWindowSubclass(videoWindow_, VideoProc, 1, 0);
    SetWindowPos(videoWindow_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    MakeResources();
    for (const auto name : FormatNames) AddCombo(combos_[3], name);
    for (const auto name : LanguageNames) AddCombo(languagePicker_, name);
    SendMessageW(languagePicker_, CB_SETCURSEL, static_cast<WPARAM>(CurrentLanguage()), 0);
}

void App::MakeResources() {
    for (auto font : fonts_) if (font) DeleteObject(font);
    const int sizes[] = {36, 22, 15, 13, 15, 15};
    const int weights[] = {FW_BOLD, FW_SEMIBOLD, FW_NORMAL, FW_NORMAL, FW_SEMIBOLD, FW_NORMAL};
    for (unsigned i = 0; i < fonts_.size(); ++i) {
        const bool chinese = i == ChineseBody || CurrentLanguage() == Language::ChineseSimplified;
        fonts_[i] = CreateFontW(-S(sizes[i]), 0, 0, 0, weights[i], FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            brand_.FontFace(i == Title, i == Heading || i == Strong, chinese));
    }
    for (unsigned i = 0; i < combos_.size(); ++i) {
        SendMessageW(combos_[i], WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
        SendMessageW(labels_[i], WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
        SendMessageW(combos_[i], CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
        SendMessageW(combos_[i], CB_SETITEMHEIGHT, 0, S(35));
    }
    SendMessageW(languagePicker_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(languagePicker_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
    SendMessageW(languagePicker_, CB_SETITEMHEIGHT, 0, S(36));
    SendMessageW(audioChoice_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(audioChoice_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
    SendMessageW(audioChoice_, CB_SETITEMHEIGHT, 0, S(35));
    SendMessageW(audioChoice_, CB_SETDROPPEDWIDTH, S(420), 0);
}

void App::ChangeLanguage() {
    const auto item = SendMessageW(languagePicker_, CB_GETCURSEL, 0, 0);
    if (item == CB_ERR) return;
    const auto language = ParseLanguage(static_cast<uint32_t>(item));
    if (language == CurrentLanguage()) return;
    if (FAILED(SaveLanguage(language))) {
        SendMessageW(languagePicker_, CB_SETCURSEL, static_cast<WPARAM>(CurrentLanguage()), 0);
        MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
        return;
    }
    SelectLanguage(language);
    MakeResources();
    for (unsigned i = 0; i < navigation_.size(); ++i) SetCaption(navigation_[i], Tr(Pages[i].name));
    SetCaption(refresh_, Tr(Msg::Refresh));
    SetCaption(previewToggle_, Tr(showPreview_ ? Msg::HidePreview : Msg::ShowPreview));
    SetCaption(add_, Tr(Msg::AddCamera));
    SetCaption(rename_, Tr(Msg::Rename));
    SetCaption(previousOutputs_, Tr(Msg::Previous));
    SetCaption(nextOutputs_, Tr(Msg::Next));
    SetCaption(fullscreenButton_, Tr(Msg::Fullscreen));
    SetCaption(volume_, Tr(Msg::Volume));
    UpdateReleaseButton();
    SetCaption(startupToggle_, Tr(StartWithWindows() ? Msg::On : Msg::Off));
    SetCaption(trayToggle_, Tr(keepInTray_ ? Msg::On : Msg::Off));
    const Msg labels[] = {Msg::VideoSource, Msg::Resolution, Msg::FrameRate, Msg::PixelFormat};
    for (unsigned i = 0; i < labels_.size(); ++i) SetCaption(labels_[i], Tr(labels[i]));
    LoadSourceChoice();
    LoadModeChoices();
    RefreshRegistration();
    UpdateControls();
    Layout();
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void App::Layout() {
    RECT client{};
    GetClientRect(hwnd_, &client);
    if (fullscreen_) {
        previewRect_ = client;
        const int width = std::min<int>(S(865), client.right - S(20));
        const int left = (client.right - width) / 2;
        playerBar_ = {left, client.bottom - S(116), left + width, client.bottom - S(24)};
        const int y = playerBar_.top + S(12);
        const int exitWidth = std::min(width / 3, S(208));
        MoveWindow(fullscreenButton_, playerBar_.right - S(13) - exitWidth, y, exitWidth, S(38), TRUE);
        MoveWindow(muteButton_, left + S(13), y, S(102), S(38), TRUE);
        const int gameWidth = std::min(width / 3, S(227));
        const int gameLeft = playerBar_.right - S(24) - exitWidth - gameWidth;
        MoveWindow(gameButton_, gameLeft, y, gameWidth, S(38), TRUE);
        volumeLabel_ = {gameLeft - S(64), y, gameLeft - S(7), y + S(38)};
        MoveWindow(volume_, left + S(126), y + S(5), std::max(1, int(volumeLabel_.left) - left - S(126)), S(28), TRUE);
        LayoutVideo();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const int top = S(132), bottom = client.bottom - S(65);
    side_ = {0, 0, S(248), client.bottom};
    main_ = {side_.right + S(34), top, client.right - S(29), bottom};
    const int rightWidth = std::clamp<int>((main_.right - main_.left) / 3, S(245), S(310));
    primary_ = {main_.left, top, main_.right - rightWidth - S(17), bottom};
    secondary_ = {main_.right - rightWidth, top, main_.right, bottom};
    for (int i = 0; i < std::ssize(navigation_); ++i) {
        ShowWindow(navigation_[i], SW_SHOWNA);
        MoveWindow(navigation_[i], S(16), S(121 + i * 58), side_.right - S(32), S(48), TRUE);
    }

    const bool overview = page_ == Page::Overview;
    const bool sources = page_ == Page::Sources;
    const bool cameras = page_ == Page::Cameras;
    const bool settings = page_ == Page::Settings;
    const auto visible = [](HWND control, bool show) { ShowWindow(control, show ? SW_SHOWNA : SW_HIDE); };
    visible(refresh_, sources);
    const bool hasFeed = !feeds_.empty();
    visible(add_, cameras || (Ready() && !hasFeed && (overview || sources)));
    visible(rename_, cameras && hasFeed);
    visible(startupToggle_, settings);
    visible(trayToggle_, settings);
    visible(languagePicker_, settings);
    visible(update_, settings);
    visible(previewToggle_, overview || settings);
    visible(audioChoice_, overview);
    visible(fullscreenButton_, overview);
    visible(gameButton_, false);
    visible(muteButton_, overview);
    visible(volume_, overview);
    visible(action_, hasFeed && (overview || cameras));
    visible(setup_, ShowSetup());
    for (unsigned i = 0; i < combos_.size(); ++i) {
        visible(combos_[i], sources || (overview && i == 0));
        visible(labels_[i], sources || (overview && i == 0));
    }

    const int inset = S(21);
    const int left = primary_.left + inset, right = primary_.right - inset;
    const int outputLeft = secondary_.left + inset, outputRight = secondary_.right - inset;
    if (cameras) LayoutOutputs(left, right, top + S(68), bottom, S(feeds_.size() == 1 ? 50 : 18), true);
    else LayoutOutputs(outputLeft, outputRight, top + S(overview ? 149 : 92), bottom,
        S(overview ? 137 : 146), overview || sources);
    if (!hasFeed && !cameras) MoveWindow(add_, outputLeft, outputEnd_ + S(36), outputRight - outputLeft, S(37), TRUE);
    if (overview) {
        previewRect_ = {left, top + S(65), right, bottom - S(182)};
        MoveWindow(previewToggle_, right - S(131), top + S(18), S(131), S(31), TRUE);
        MoveWindow(labels_[0], left, bottom - S(102), S(120), S(28), TRUE);
        MoveWindow(combos_[0], left + S(122), bottom - S(113), right - left - S(122), S(235), TRUE);
        MoveWindow(audioChoice_, left + S(122), bottom - S(64), right - left - S(122), S(235), TRUE);
        playerBar_ = {left, bottom - S(173), right, bottom - S(121)};
        const int y = playerBar_.top + S(7);
        const int fullWidth = std::min((right - left) / 3, S(138));
        MoveWindow(muteButton_, left, y, S(100), S(36), TRUE);
        MoveWindow(fullscreenButton_, right - fullWidth, y, fullWidth, S(36), TRUE);
        volumeLabel_ = {right - fullWidth - S(63), y, right - fullWidth - S(6), y + S(36)};
        MoveWindow(volume_, left + S(108), y + S(4), volumeLabel_.left - left - S(108), S(28), TRUE);
    }
    if (sources) {
        primary_.bottom = std::min(bottom, top + S(365));
        MoveWindow(refresh_, main_.right - S(165), S(47), S(165), S(37), TRUE);
        MoveWindow(labels_[0], left, top + S(72), right - left, S(19), TRUE);
        MoveWindow(combos_[0], left, top + S(96), right - left, S(235), TRUE);
        const int width = (right - left - S(16)) / 2;
        for (int i = 1; i <= 3; ++i) {
            const int x = i == 2 ? left + width + S(16) : left;
            const int y = top + S(i == 3 ? 228 : 150);
            MoveWindow(labels_[i], x, y, width, S(20), TRUE);
            MoveWindow(combos_[i], x, y + S(24), width, S(235), TRUE);
        }
    }
    if (cameras) {
        MoveWindow(add_, main_.right - S(142), S(47), S(142), S(37), TRUE);
        MoveWindow(rename_, outputLeft, top + S(250), outputRight - outputLeft, S(36), TRUE);
    }
    if (overview || cameras) {
        MoveWindow(action_, outputLeft, overview ? outputEnd_ + S(12) : top + S(202), outputRight - outputLeft, S(40), TRUE);
        MoveWindow(setup_, outputLeft, bottom - S(57), outputRight - outputLeft, S(36), TRUE);
    }
    if (settings) {
        primary_ = {main_.left, top, std::min<LONG>(main_.right, main_.left + S(855)), top + S(505)};
        const int edge = primary_.right - inset;
        MoveWindow(previewToggle_, edge - S(175), top + S(81), S(175), S(36), TRUE);
        MoveWindow(startupToggle_, edge - S(104), top + S(152), S(104), S(36), TRUE);
        MoveWindow(trayToggle_, edge - S(104), top + S(223), S(104), S(36), TRUE);
        MoveWindow(languagePicker_, edge - S(184), top + S(292), S(184), S(222), TRUE);
        MoveWindow(setup_, edge - S(218), top + S(365), S(218), S(36), TRUE);
        MoveWindow(update_, edge - S(204), top + S(436), S(204), S(36), TRUE);
    }
    LayoutVideo();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::LayoutVideo() {
    if (!videoWindow_) return;
    if (page_ == Page::Overview) {
        const auto& r = previewRect_;
        MoveWindow(videoWindow_, r.left, r.top, r.right - r.left, r.bottom - r.top, FALSE);
        MoveWindow(playerBackground_, playerBar_.left, playerBar_.top, playerBar_.right - playerBar_.left,
            playerBar_.bottom - playerBar_.top, TRUE);
        MoveWindow(audioNotice_, playerBar_.left, playerBar_.top - S(43), playerBar_.right - playerBar_.left, S(37), TRUE);
    }
    ShowWindow(videoWindow_, gpuActive_ && PreviewEvent() ? SW_SHOWNA : SW_HIDE);
    UpdateOverlay();
}

void App::UpdateOverlay() {
    const bool bar = fullscreen_ && controlsVisible_;
    const bool warning = (bar || (!fullscreen_ && page_ == Page::Overview)) &&
        (audioError_ || (fullscreen_ && !IsWindowEnabled(volume_)));
    ShowWindow(playerBackground_, bar ? SW_SHOWNA : SW_HIDE);
    ShowWindow(audioNotice_, warning ? SW_SHOWNA : SW_HIDE);
    if (bar) InvalidateRect(playerBackground_, nullptr, FALSE);
    if (warning) InvalidateRect(audioNotice_, nullptr, FALSE);
}

void App::ToggleFullscreen() {
    if (fullscreen_) {
        fullscreen_ = false;
        controlsVisible_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, windowStyle_);
        SetWindowPlacement(hwnd_, &placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
        SetCaption(fullscreenButton_, Tr(Msg::Fullscreen));
        Layout();
        SetFocus(fullscreenButton_);
        if (!showPreview_) ReleasePreview();
        return;
    }
    if (page_ != Page::Overview || feeds_.empty() || closing_) return;
    MONITORINFO screen{sizeof(screen)};
    if (!GetWindowPlacement(hwnd_, &placement_) ||
        !GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &screen)) return;
    if (IsZoomed(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    windowStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    fullscreen_ = true;
    for (HWND child = GetWindow(hwnd_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        ShowWindow(child, SW_HIDE);
    }
    SetWindowLongPtrW(hwnd_, GWL_STYLE, (windowStyle_ & ~LONG_PTR(WS_OVERLAPPEDWINDOW)) | WS_POPUP);
    const auto& r = screen.rcMonitor;
    SetWindowPos(hwnd_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
    SetCaption(fullscreenButton_, Tr(Msg::ExitFullscreen));
    Layout();
    SetFocus(hwnd_);
    RevealPlayerControls();
}

void App::ShowPlayerControls(bool show) {
    if (controlsVisible_ == show) return;
    controlsVisible_ = show;
    if (!show && GetForegroundWindow() == hwnd_) SetFocus(hwnd_);
    UpdateGameButton();
    for (const auto control : {muteButton_, volume_, gameButton_, fullscreenButton_}) {
        ShowWindow(control, show ? SW_SHOWNA : SW_HIDE);
    }
    UpdateOverlay();
    InvalidateRect(hwnd_, &playerBar_, FALSE);
}

void App::UpdateGameButton() {
    const bool available = gpuActive_ && renderer_.SupportsTearing();
    SetCaption(gameButton_, Tr(!available ? Msg::GameUnavailable : gameMode_ ? Msg::GameOn : Msg::GameOff));
    EnableWindow(gameButton_, available);
}

void App::RevealPlayerControls() {
    controlsUntil_ = GetTickCount64() + 2700;
    ShowPlayerControls(true);
}

void App::LayoutOutputs(int left, int right, int top, int bottom, int footer, bool visible) {
    const unsigned count = static_cast<unsigned>(feeds_.size());
    const bool cameraRows = page_ == Page::Cameras;
    const int row = S(cameraRows ? 57 : 42), pager = S(41);
    const unsigned fit = static_cast<unsigned>(std::max(1, (bottom - top - footer) / row));
    const bool paged = count > fit;
    const unsigned capacity = paged ? static_cast<unsigned>(std::max(1, (bottom - top - footer - pager) / row)) : fit;
    if (visible && outputsPerPage_ != capacity) {
        outputsPerPage_ = capacity;
        outputPage_ = selected_ / capacity;
    }
    outputPage_ = std::min(outputPage_, count ? (count - 1) / outputsPerPage_ : 0U);
    const unsigned first = outputPage_ * outputsPerPage_;
    const unsigned end = std::min(count, first + outputsPerPage_);
    for (unsigned i = 0; i < outputButtons_.size(); ++i) {
        const auto button = outputButtons_[i];
        const bool show = visible && i >= first && i < end;
        if (show) {
            const int y = top + static_cast<int>(i - first) * row;
            const int removeWidth = cameraRows ? S(130) : 0;
            MoveWindow(button, left, y, right - left - removeWidth - (cameraRows ? S(8) : 0),
                S(cameraRows ? 50 : 36), TRUE);
            if (cameraRows) MoveWindow(removeButtons_[i], right - removeWidth, y + S(7), removeWidth, S(36), TRUE);
        }
        ShowWindow(button, show ? SW_SHOWNA : SW_HIDE);
        ShowWindow(removeButtons_[i], show && cameraRows ? SW_SHOWNA : SW_HIDE);
    }
    outputEnd_ = top + static_cast<int>(end - first) * row;
    if (visible && paged) {
        const int width = (right - left - S(8)) / 2;
        MoveWindow(previousOutputs_, left, outputEnd_, width, S(32), TRUE);
        MoveWindow(nextOutputs_, right - width, outputEnd_, width, S(32), TRUE);
        EnableWindow(previousOutputs_, first != 0);
        EnableWindow(nextOutputs_, end < count);
        outputEnd_ += pager;
    }
    ShowWindow(previousOutputs_, visible && paged ? SW_SHOWNA : SW_HIDE);
    ShowWindow(nextOutputs_, visible && paged ? SW_SHOWNA : SW_HIDE);
}

void App::ShowPage(Page page) {
    if (page_ == page) return;
    if (page_ == Page::Overview) ReleasePreview();
    page_ = page;
    outputPage_ = selected_ / outputsPerPage_;
    Layout();
    for (const auto button : navigation_) InvalidateRect(button, nullptr, FALSE);
}

bool App::AddTrayIcon() {
    if (trayIconVisible_) return true;
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = hwnd_;
    icon.uID = TrayIconId;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    icon.uCallbackMessage = TrayMessage;
    icon.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    wcscpy_s(icon.szTip, ProductName);
    if (!Shell_NotifyIconW(NIM_ADD, &icon)) return false;
    icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &icon);
    trayIconVisible_ = true;
    return true;
}

void App::RemoveTrayIcon() {
    if (!trayIconVisible_) return;
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = hwnd_;
    icon.uID = TrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    trayIconVisible_ = false;
}

void App::ShowFromTray() {
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void App::TrayEvent(UINT message) {
    if (message == WM_CONTEXTMENU || message == WM_RBUTTONUP) {
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, TrayOpen, Tr(Msg::OpenApp));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, TrayExit, Tr(Msg::Exit));
        SetMenuDefaultItem(menu, TrayOpen, FALSE);
        POINT pointer{};
        GetCursorPos(&pointer);
        SetForegroundWindow(hwnd_);
        const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pointer.x, pointer.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        Command(selected, BN_CLICKED);
    } else if (message == NIN_SELECT || message == NIN_KEYSELECT || message == WM_LBUTTONDBLCLK) {
        ShowFromTray();
    }
}

void App::BeginExit() {
    if (closing_) return;
    closing_ = true;
    RemoveTrayIcon();
    for (auto& feed : feeds_) feed->route.SetSource(0);
    for (auto& session : sessions_) session.capture->Stop();
    Tick();
}

void App::RefreshRegistration() {
    const bool completed = setupOperation_.valid();
    if (completed && setupOperation_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const HRESULT result = completed ? setupOperation_.get() : S_OK;
    const auto slots = RegisteredCameraSlots();
    const auto driver = InstalledDriverModule();
    const bool ready = InstalledProtocol() == CameraProtocol && !driver.empty() &&
        GetFileAttributesW(driver.c_str()) != INVALID_FILE_ATTRIBUTES;
    Channel preferred = feeds_.empty() ? MaxCameraCount : Selected().channel;
    if (completed && SUCCEEDED(result) && pendingSetup_.change == CameraChange::Add) preferred = pendingSetup_.channel;
    bool changed = slots != registered_ || ready != ready_;
    for (const auto& feed : feeds_) changed |= ReadCameraName(feed->channel) != feed->name;
    registered_ = slots;
    ready_ = ready;
    if (changed) {
        ReleasePreview();
        auto previous = std::move(feeds_);
        feeds_.clear();
        for (Channel channel = 0; channel < MaxCameraCount; ++channel) {
            if (!slots[channel]) continue;
            const auto found = std::ranges::find_if(previous, [&](const auto& item) { return item && item->channel == channel; });
            if (found == previous.end()) feeds_.push_back(std::make_unique<Feed>(channel));
            else feeds_.push_back(std::move(*found));
        }
        previous.clear();
        for (const auto& session : sessions_) {
            if (std::ranges::none_of(feeds_, [&](const auto& feed) { return feed->capture == session.capture; })) {
                session.capture->Stop();
            }
        }
        for (unsigned i = 0; i < feeds_.size(); ++i) {
            auto& feed = *feeds_[i];
            feed.name = ReadCameraName(feed.channel);
            SetCaption(outputButtons_[i], feed.name.c_str());
        }
        const auto match = std::ranges::find_if(feeds_, [&](const auto& item) { return item->channel == preferred; });
        selected_ = match != feeds_.end() ? static_cast<Channel>(match - feeds_.begin()) :
            feeds_.empty() ? 0 : std::min(selected_, static_cast<Channel>(feeds_.size() - 1));
        if (!feeds_.empty()) SelectFeed(selected_);
        else {
            LoadSourceChoice();
            LoadModeChoices();
            UpdateControls();
        }
        outputPage_ = selected_ / outputsPerPage_;
        Layout();
    }
    UpdateRegistrationControls();
    if (completed && FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        const auto message = result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) && pendingSetup_.change == CameraChange::Rename
            ? std::wstring(Tr(Msg::NameExists)) : Display(Msg::CameraChangeFailed, static_cast<unsigned long>(result));
        MessageBoxW(hwnd_, message.c_str(), Tr(Msg::SetupTitle), MB_OK | MB_ICONWARNING);
    }
}

void App::UpdateRegistrationControls() {
    const bool available = !setupOperation_.valid() && !closing_;
    EnableWindow(setup_, available);
    SetCaption(setup_, registered_.any() ? Tr(Msg::UpdateCameras) : Tr(Msg::InstallCameras));
    EnableWindow(add_, Ready() && !registered_.all() && available);
    EnableWindow(rename_, Ready() && !feeds_.empty() && available);
    for (unsigned i = 0; i < removeButtons_.size(); ++i) {
        if (i < feeds_.size()) SetCaption(removeButtons_[i], Display(Msg::RemoveNamedCamera, feeds_[i]->name.c_str()).c_str());
        EnableWindow(removeButtons_[i], Ready() && feeds_.size() > 1 && i < feeds_.size() && available);
    }
}

void App::LoadDevices() {
    audioInputs_ = AudioInputs();
    lastDeviceCheck_ = GetTickCount64();
    std::vector<Device> found;
    enumeration_ = EnumerateDevices(found);
    if (SUCCEEDED(enumeration_)) {
        devices_ = std::move(found);
        std::erase_if(scanned_, [&](const auto& entry) {
            return std::ranges::find(sessions_, entry.first, &InputSession::input) == sessions_.end();
        });
    }
    LoadSourceChoice();
    LoadModeChoices();
    QueueModeScan();
    UpdateControls();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::LoadAudioChoice() {
    const auto device = feeds_.empty() ? devices_.end() :
        std::ranges::find(devices_, Selected().saved.input, &Device::id);
    matchedAudio_ = device == devices_.end() ? L"" : MatchedAudioInput(audioInputs_, device->name);
    SendMessageW(audioChoice_, CB_RESETCONTENT, 0, 0);
    const auto match = std::ranges::find(audioInputs_, matchedAudio_, &Device::id);
    AddCombo(audioChoice_, match == audioInputs_.end() ? Tr(Msg::ChooseAudio) :
        Display(Msg::AutomaticAudio, match->name.substr(0, 220).c_str()));
    const auto settings = feeds_.empty() ? MonitorSettings{} : Selected().monitor;
    unsigned selected = 0;
    for (unsigned i = 0; i < audioInputs_.size(); ++i) {
        const auto& input = audioInputs_[i];
        auto name = input.name;
        if (std::ranges::count(audioInputs_, name, &Device::name) > 1) {
            const auto ordinal = std::count_if(audioInputs_.begin(), audioInputs_.begin() + i,
                [&](const Device& other) { return other.name == name; });
            name += L" (" + std::to_wstring(ordinal + 1) + L")";
        }
        AddCombo(audioChoice_, name);
        if (input.id == settings.endpoint) selected = i + 1;
    }
    if (!settings.endpoint.empty() && !selected) {
        AddCombo(audioChoice_, Tr(Msg::SavedDisconnected));
        selected = static_cast<unsigned>(audioInputs_.size()) + 1;
    }
    SendMessageW(audioChoice_, CB_SETCURSEL, selected, 0);
    SendMessageW(volume_, TBM_SETPOS, TRUE, settings.volume);
    EnableWindow(audioChoice_, !feeds_.empty());
    UpdateMonitor();
}

void App::UpdateMonitor() {
    const auto* feed = feeds_.empty() ? nullptr : &Selected();
    const auto& endpoint = feed && !feed->monitor.endpoint.empty() ? feed->monitor.endpoint : matchedAudio_;
    const bool available = feed && !endpoint.empty() && !closing_;
    const bool muted = !feed || feed->monitor.muted;
    const bool listen = available && !muted && Status(*feed).state == CaptureState::Live;
    monitor_.Listen(listen ? endpoint : L"", listen ? feed->monitor.volume : 0);
    const bool error = listen && FAILED(monitor_.Status());
    if (error != audioError_) {
        audioError_ = error;
        UpdateOverlay();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    SetCaption(muteButton_, Tr(muted ? Msg::Listen : Msg::Mute));
    EnableWindow(muteButton_, available);
    EnableWindow(volume_, available);
}

void App::SetMonitor(MonitorSettings settings) {
    auto& feed = Selected();
    if (FAILED(SaveMonitorSettings(feed.channel, settings))) {
        MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
    } else {
        feed.monitor = std::move(settings);
    }
    SendMessageW(volume_, TBM_SETPOS, TRUE, feed.monitor.volume);
    UpdateMonitor();
    UpdateOverlay();
    InvalidateRect(hwnd_, &playerBar_, FALSE);
}

void App::ChangeVolume(int value) {
    if (feeds_.empty() || !IsWindowEnabled(volume_)) return;
    auto settings = Selected().monitor;
    settings.volume = std::clamp(value, 0, 100);
    settings.muted = !settings.volume;
    SetMonitor(std::move(settings));
}

void App::Mute() {
    if (feeds_.empty() || !IsWindowEnabled(muteButton_)) return;
    auto settings = Selected().monitor;
    settings.muted = !settings.muted;
    if (!settings.muted && settings.volume == 0) settings.volume = 50;
    SetMonitor(std::move(settings));
}

void App::DrawPlayerControls(HDC dc) {
    if (fullscreen_) {
        Rounded(dc, playerBar_, S(18), Panel, Border);
        DrawTextLine(dc, {playerBar_.left + S(12), playerBar_.top + S(55), playerBar_.right - S(12),
            playerBar_.bottom - S(6)}, Small, Tr(Msg::GameHint), Muted, DT_CENTER);
    }
    const bool available = IsWindowEnabled(volume_);
    const auto value = available && !feeds_.empty() ? std::to_wstring(Selected().monitor.volume) + L"%" : L"—";
    DrawTextLine(dc, volumeLabel_, Strong, value, !available || Selected().monitor.muted ? Muted : Cyan, DT_CENTER);
}

void App::DrawVolume(HDC dc) {
    RECT bounds{}, thumb{};
    GetClientRect(volume_, &bounds);
    SendMessageW(volume_, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
    const int x = (thumb.left + thumb.right) / 2;
    const int y = bounds.bottom / 2;
    const bool enabled = IsWindowEnabled(volume_);
    const bool playing = enabled && !feeds_.empty() && !Selected().monitor.muted;
    const auto accent = playing ? Cyan : Muted;
    Fill(dc, bounds, Panel);
    Rounded(dc, {S(5), y - S(2), bounds.right - S(5), y + S(2)}, S(4), Border, Border);
    if (enabled && x > S(5)) Rounded(dc, {S(5), y - S(2), x, y + S(2)}, S(4), accent, accent);
    Dot(dc, x - S(6), y - S(6), S(12), enabled ? Foreground : Border);
    if (GetFocus() == volume_) DrawFocusRect(dc, &bounds);
}

void App::LoadSourceChoice() {
    LoadAudioChoice();
    auto input = combos_[0];
    SendMessageW(input, CB_RESETCONTENT, 0, 0);
    if (feeds_.empty()) {
        AddCombo(input, Tr(Msg::NoVirtualCameras));
        SendMessageW(input, CB_SETCURSEL, 0, 0);
        return;
    }
    const auto& feed = Selected();
    AddCombo(input, devices_.empty() ? Tr(Msg::NoDevices) : Tr(Msg::ChooseSource));
    int selected = 0;
    for (unsigned i = 0; i < devices_.size(); ++i) {
        const auto& device = devices_[i];
        auto name = device.name;
        if (std::ranges::count(devices_, device.name, &Device::name) > 1) {
            const auto earlier = std::count_if(devices_.begin(), devices_.begin() + i, [&](const Device& other) {
                return other.name == device.name;
            });
            name += L" (" + std::to_wstring(earlier + 1) + L")";
        }
        AddCombo(input, name, i + 1);
        if (device.id == feed.saved.input) selected = static_cast<int>(i + 1);
    }
    if (!feed.saved.input.empty() && selected == 0) {
        AddCombo(input, Tr(Msg::SavedDisconnected));
        selected = static_cast<int>(devices_.size() + 1);
    }
    SendMessageW(input, CB_SETCURSEL, selected, 0);
}

const ModeScan* App::ModesFor(const std::wstring& input) const {
    const auto found = scanned_.find(input);
    return found == scanned_.end() ? nullptr : &found->second;
}

bool App::Connected(const std::wstring& input) const {
    return std::ranges::find(devices_, input, &Device::id) != devices_.end();
}

bool App::AwaitingInput(const Feed& feed) const {
    const auto* modes = ModesFor(feed.saved.input);
    return feed.resumePending && (!Connected(feed.saved.input) || !modes || modes->modes.empty());
}

void App::QueueModeScan() {
    if (scan_.valid() || closing_ || feeds_.empty()) return;
    const auto needsScan = [&](const Feed& feed) { return Connected(feed.saved.input) && !ModesFor(feed.saved.input); };
    const Feed* next = needsScan(Selected()) ? &Selected() : nullptr;
    for (const auto& feed : feeds_) {
        if (!next && feed->resumePending && needsScan(*feed)) next = feed.get();
    }
    if (!next) return;
    scan_ = std::async(std::launch::async, [input = next->saved.input] {
        ModeScan scan{input, {}};
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(initialized)) {
            scan.result = initialized;
            return scan;
        }
        try {
            scan.result = EnumerateCaptureModes(input, scan.modes);
        } catch (const std::bad_alloc&) {
            scan.result = E_OUTOFMEMORY;
        }
        CoUninitialize();
        return scan;
    });
}

void App::PollModes() {
    if (!scan_.valid() || scan_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto scan = scan_.get();
    const auto input = scan.input;
    for (const auto& feed : feeds_) {
        if (feed->saved.input == input && SUCCEEDED(scan.result)) SaveModes(feed->channel, scan.modes);
    }
    scanned_.insert_or_assign(input, std::move(scan));
    if (!feeds_.empty() && Selected().saved.input == input) {
        LoadModeChoices();
        InvalidateRect(hwnd_, &main_, FALSE);
    }
}

void App::LoadModeChoices(const Size* chosen) {
    resolutionChoices_.clear();
    rateChoices_.clear();
    SendMessageW(combos_[1], CB_RESETCONTENT, 0, 0);
    SendMessageW(combos_[2], CB_RESETCONTENT, 0, 0);
    if (feeds_.empty()) {
        SendMessageW(combos_[3], CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        return;
    }
    const auto& feed = Selected();
    auto preferred = ModeOf(feed.saved.profile);
    if (chosen) preferred.size = *chosen;
    const auto* scan = ModesFor(feed.saved.input);
    if (!scan || scan->modes.empty()) {
        const auto message = !Connected(feed.saved.input) ? Tr(Msg::ChooseDevice) :
            scan ? Tr(Msg::NoModes) : Tr(Msg::ReadingModes);
        AddCombo(combos_[1], message);
        AddCombo(combos_[2], L"—");
        SendMessageW(combos_[1], CB_SETCURSEL, 0, 0);
        SendMessageW(combos_[2], CB_SETCURSEL, 0, 0);
        return;
    }
    const auto display = ClosestMode(scan->modes, preferred);
    for (const auto mode : scan->modes) {
        if (std::ranges::find(resolutionChoices_, mode.size) == resolutionChoices_.end()) {
            resolutionChoices_.push_back(mode.size);
            AddCombo(combos_[1], SizeText(mode.size));
        }
        if (mode.size == display.size) {
            rateChoices_.push_back(mode);
            AddCombo(combos_[2], RateText(FramesPerSecond(mode)));
        }
    }
    SendMessageW(combos_[1], CB_SETCURSEL, std::ranges::find(resolutionChoices_, display.size) - resolutionChoices_.begin(), 0);
    SendMessageW(combos_[2], CB_SETCURSEL, std::ranges::find(rateChoices_, display) - rateChoices_.begin(), 0);
}

VideoMode App::DisplayedMode() const {
    const auto item = SendMessageW(combos_[2], CB_GETCURSEL, 0, 0);
    return item >= 0 && static_cast<size_t>(item) < rateChoices_.size() ? rateChoices_[item] : ModeOf(Selected().saved.profile);
}

void App::SelectFeed(Channel channel) {
    if (channel >= feeds_.size()) return;
    if (channel != selected_) ReleasePreview();
    selected_ = channel;
    const auto& profile = Selected().saved.profile;
    outputPage_ = selected_ / outputsPerPage_;
    LoadSourceChoice();
    LoadModeChoices();
    SendMessageW(combos_[3], CB_SETCURSEL, std::ranges::find(Formats, profile.format) - std::begin(Formats), 0);
    preview_.clear();
    QueueModeScan();
    UpdateControls();
    if (page_ != Page::Settings) Layout();
    for (const auto button : outputButtons_) InvalidateRect(button, nullptr, FALSE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::SaveChoice(int id) {
    if (feeds_.empty()) return;
    auto& feed = Selected();
    if (feed.capture) return;
    const auto item = SendMessageW(combos_[id - SourceChoice], CB_GETCURSEL, 0, 0);
    if (item == CB_ERR) return;
    auto settings = feed.saved;
    if (id == SourceChoice) {
        const auto index = SendMessageW(combos_[0], CB_GETITEMDATA, item, 0);
        settings.input = index > 0 && static_cast<size_t>(index) <= devices_.size() ? devices_[index - 1].id : L"";
        const bool changed = settings.input != feed.saved.input;
        if (SaveFeed(selected_, std::move(settings))) {
            if (changed) {
                SetMonitor({L"", feed.monitor.volume, true});
                LoadAudioChoice();
            }
            const auto* modes = ModesFor(feed.saved.input);
            SaveModes(feed.channel, modes ? modes->modes : std::vector<VideoMode>{});
            LoadModeChoices();
            QueueModeScan();
        } else LoadSourceChoice();
    } else {
        const auto index = static_cast<size_t>(item);
        if (id == ResolutionChoice && index < resolutionChoices_.size()) {
            const auto size = resolutionChoices_[index];
            LoadModeChoices(&size);
        }
        if (id == ResolutionChoice || id == RateChoice) {
            const auto mode = DisplayedMode();
            settings.profile.size = mode.size;
            settings.profile.fps = mode.numerator;
            settings.profile.fpsDenominator = mode.denominator;
        }
        if (id == FormatChoice && index < std::size(Formats)) settings.profile.format = Formats[index];
        if (!SaveFeed(selected_, std::move(settings))) SelectFeed(selected_);
    }
    UpdateControls();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::Command(int id, int event) {
    if (closing_) return;
    if (id == AudioChoice && event == CBN_SELCHANGE && !feeds_.empty()) {
        const auto item = SendMessageW(audioChoice_, CB_GETCURSEL, 0, 0);
        if (item < 0 || static_cast<size_t>(item) > audioInputs_.size()) return;
        auto settings = Selected().monitor;
        settings.endpoint = item ? audioInputs_[item - 1].id : L"";
        SetMonitor(std::move(settings));
        LoadAudioChoice();
        return;
    }
    if (id == LanguageChoice && event == CBN_SELCHANGE) ChangeLanguage();
    if (id >= SourceChoice && id <= FormatChoice && event == CBN_SELCHANGE) SaveChoice(id);
    if (event != BN_CLICKED) return;
    if (id == ToggleGame && fullscreen_) {
        RevealPlayerControls();
        if (!gpuActive_ || !renderer_.SupportsTearing()) return;
        if (SUCCEEDED(SaveGameMode(!gameMode_))) {
            gameMode_ = !gameMode_;
            UpdateGameButton();
        } else MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
        return;
    }
    if (id == Fullscreen) {
        ToggleFullscreen();
        return;
    }
    if (id == ToggleMute) {
        Mute();
        return;
    }
    if (id >= OutputButton && id < OutputButton + MaxCameraCount) {
        if (page_ != Page::Settings) SelectFeed(id - OutputButton);
        return;
    }
    if (id >= RemoveButton && id < RemoveButton + MaxCameraCount) {
        if (page_ == Page::Cameras && Ready() && !setupOperation_.valid() && feeds_.size() > 1) RemoveFeed(id - RemoveButton);
        return;
    }
    if (id == PreviousOutputs || id == NextOutputs) {
        if (id == PreviousOutputs && outputPage_) --outputPage_;
        if (id == NextOutputs && (outputPage_ + 1) * outputsPerPage_ < feeds_.size()) ++outputPage_;
        Layout();
        if (!feeds_.empty()) SetFocus(outputButtons_[outputPage_ * outputsPerPage_]);
        return;
    }
    if (id == TrayOpen) {
        ShowFromTray();
        return;
    }
    if (id == TrayExit) {
        BeginExit();
        return;
    }
    if (id >= NavOverview && id <= NavSettings) {
        ShowPage(static_cast<Page>(id - NavOverview));
        return;
    }
    if (id == Refresh) LoadDevices();
    if (id == CheckUpdate) CheckUpdates(true);
    if (id == Setup && !Ready()) LaunchSetup({CameraChange::Install});
    if (id == AddCamera && Ready()) {
        for (Channel channel = 0; channel < MaxCameraCount; ++channel) {
            if (registered_[channel]) continue;
            LaunchSetup({CameraChange::Add, channel});
            break;
        }
    }
    if (Ready() && !feeds_.empty() && !setupOperation_.valid()) {
        if (id == Rename) RenameFeed();
    }
    if (id == TogglePreview) {
        const HRESULT saved = SavePreviewEnabled(!showPreview_);
        if (SUCCEEDED(saved)) {
            showPreview_ = !showPreview_;
            SetCaption(previewToggle_, showPreview_ ? Tr(Msg::HidePreview) : Tr(Msg::ShowPreview));
            if (!showPreview_) ReleasePreview();
        } else MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == ToggleStartup) {
        const bool enable = !StartWithWindows();
        const HRESULT saved = SaveStartWithWindows(enable);
        if (SUCCEEDED(saved)) SetCaption(startupToggle_, enable ? Tr(Msg::On) : Tr(Msg::Off));
        else MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == ToggleTray) {
        const HRESULT saved = SaveKeepInTray(!keepInTray_);
        if (SUCCEEDED(saved)) {
            keepInTray_ = !keepInTray_;
            SetCaption(trayToggle_, keepInTray_ ? Tr(Msg::On) : Tr(Msg::Off));
            if (keepInTray_) AddTrayIcon();
            else RemoveTrayIcon();
        } else MessageBoxW(hwnd_, Tr(Msg::SettingsSaveError), ProductName, MB_OK | MB_ICONWARNING);
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == RunFeed && !feeds_.empty()) {
        if (Selected().capture) StopFeed();
        else if (AwaitingInput(Selected())) {
            auto settings = Selected().saved;
            settings.enabled = false;
            if (SaveFeed(selected_, std::move(settings))) Selected().resumePending = false;
        }
        else StartFeed(selected_, false);
        UpdateControls();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void App::RenameFeed() {
    const auto channel = Selected().channel;
    RenameRequest request{Selected().name, fonts_[Body]};
    if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(102), hwnd_, RenameDialog,
        reinterpret_cast<LPARAM>(&request)) != IDOK || feeds_.empty() || Selected().channel != channel ||
        request.name == Selected().name) return;
    SetupRequest change{CameraChange::Rename, channel};
    wcscpy_s(change.name, request.name.c_str());
    LaunchSetup(change);
}

void App::RemoveFeed(Channel row) {
    if (row >= feeds_.size()) return;
    const auto channel = feeds_[row]->channel;
    const auto confirm = Display(Msg::ConfirmRemove, feeds_[row]->name.c_str());
    if (MessageBoxW(hwnd_, confirm.c_str(), Tr(Msg::RemoveCamera),
        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) LaunchSetup({CameraChange::Remove, channel});
}

void App::LaunchSetup(SetupRequest request) {
    if (setupOperation_.valid()) return;
    pendingSetup_ = request;
    setupOperation_ = std::async(std::launch::async, [this, request] {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized)) return initialized;
        HRESULT result{};
        try {
            result = setupSession_.Run(hwnd_, request);
        } catch (const std::bad_alloc&) {
            result = E_OUTOFMEMORY;
        }
        CoUninitialize();
        return result;
    });
    UpdateRegistrationControls();
}

void App::CheckUpdates(bool manual) {
    if (updateCheck_.valid() || updateDownload_.valid()) return;
    if (manual && updateRelease_) {
        ShowRelease();
        return;
    }
    manualCheck_ = manual;
    updateStatus_ = Msg::CheckingUpdates;
    updateCheck_ = std::async(std::launch::async, [] {
        const HRESULT initialized = RoInitialize(RO_INIT_MULTITHREADED);
        if (FAILED(initialized)) throw initialized;
        try {
            auto result = CheckForUpdate();
            RoUninitialize();
            return result;
        } catch (...) {
            RoUninitialize();
            throw;
        }
    });
    UpdateReleaseButton();
}

void App::UpdateReleaseButton() {
    EnableWindow(update_, !updateCheck_.valid() && !updateDownload_.valid() && !closing_);
    SetCaption(update_, Tr(updateRelease_ ? Msg::ViewUpdate : Msg::CheckUpdates));
    if (page_ == Page::Settings) InvalidateRect(hwnd_, &main_, FALSE);
}

void App::PollUpdates() {
    if (updateCheck_.valid() && updateCheck_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            updateRelease_ = updateCheck_.get();
            updateStatus_ = updateRelease_ ? Msg::UpdateAvailable : Msg::UpToDate;
            offerUpdate_ = updateRelease_.has_value();
        } catch (...) {
            updateStatus_ = Msg::UpdateFailed;
        }
        UpdateReleaseButton();
        if (manualCheck_ && !offerUpdate_ && !closing_) {
            MessageBoxW(hwnd_, Tr(updateStatus_), Tr(Msg::SoftwareUpdates), MB_OK | MB_ICONINFORMATION);
        }
    }
    if (updateDownload_.valid() && updateDownload_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::filesystem::path installer;
        try {
            installer = updateDownload_.get();
            if (!closing_ && ApplyUpdate(installer)) {
                BeginExit();
                return;
            }
        } catch (...) {
        }
        if (!installer.empty()) DiscardUpdate(installer);
        updateStatus_ = Msg::DownloadFailed;
        UpdateReleaseButton();
        if (!closing_) MessageBoxW(hwnd_, Tr(updateStatus_), Tr(Msg::SoftwareUpdates), MB_OK | MB_ICONWARNING);
    }
    if (offerUpdate_ && !closing_ && !fullscreen_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) &&
        IsWindowEnabled(hwnd_) && !setupOperation_.valid()) ShowRelease();
}

void App::ShowRelease() {
    offerUpdate_ = false;
    const auto title = Display(Msg::AvailableVersion, updateRelease_->version.c_str());
    const auto notes = updateRelease_->notes.empty() ? std::wstring(Tr(Msg::NoReleaseNotes)) : updateRelease_->notes;
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, Tr(Msg::InstallUpdate)}, {IDCANCEL, Tr(Msg::Later)}};
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = hwnd_;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_EXPANDED_BY_DEFAULT | TDF_SIZE_TO_CONTENT;
    dialog.pszWindowTitle = Tr(Msg::SoftwareUpdates);
    dialog.pszMainInstruction = title.c_str();
    dialog.pszContent = Tr(Msg::UpdateRestart);
    dialog.pszExpandedInformation = notes.c_str();
    dialog.pszExpandedControlText = Tr(Msg::HideChanges);
    dialog.pszCollapsedControlText = Tr(Msg::ShowChanges);
    dialog.cButtons = ARRAYSIZE(buttons);
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDCANCEL;
    int selected{};
    if (FAILED(TaskDialogIndirect(&dialog, &selected, nullptr, nullptr)) || selected != IDOK || closing_) return;
    updateStatus_ = Msg::DownloadingUpdate;
    updateDownload_ = std::async(std::launch::async, [release = *updateRelease_] { return DownloadUpdate(release); });
    UpdateReleaseButton();
}

bool App::SaveFeed(Channel channel, CameraSettings settings) {
    auto& feed = *feeds_[channel];
    feed.error = SaveCameraSettings(feed.channel, settings);
    if (FAILED(feed.error)) return false;
    feed.saved = std::move(settings);
    return true;
}

void App::StartFeed(Channel channel, bool restoring) {
    auto& feed = *feeds_[channel];
    const auto* modes = ModesFor(feed.saved.input);
    if (!Connected(feed.saved.input) || !modes || modes->modes.empty() || feed.capture) return;
    if (!restoring) {
        const auto mode = DisplayedMode();
        auto settings = feed.saved;
        settings.profile.size = mode.size;
        settings.profile.fps = mode.numerator;
        settings.profile.fpsDenominator = mode.denominator;
        settings.enabled = true;
        if (!SaveFeed(channel, std::move(settings))) return;
    } else if (std::ranges::find(modes->modes, ModeOf(feed.saved.profile)) == modes->modes.end()) {
        return;
    }
    feed.error = feed.route.Status();
    feed.resumePending = false;
    if (FAILED(feed.error)) return;
    const auto existing = std::ranges::find(sessions_, feed.saved.input, &InputSession::input);
    if (existing != sessions_.end()) {
        const auto state = existing->capture->Status().state;
        if (state == CaptureState::Stopping || state == CaptureState::Idle) {
            feed.error = HRESULT_FROM_WIN32(ERROR_BUSY);
            feed.resumePending = true;
            return;
        }
        feed.capture = existing->capture;
    } else {
        auto capture = std::make_shared<Capture>();
        feed.error = capture->Start(feed.saved.input, feed.saved.profile);
        if (FAILED(feed.error)) return;
        sessions_.push_back({feed.saved.input, capture});
        feed.capture = std::move(capture);
    }
    feed.route.SetSource(feed.capture->SourceKey());
    InvalidateRect(hwnd_, &main_, FALSE);
}

void App::StopFeed() {
    auto& feed = Selected();
    auto settings = feed.saved;
    settings.enabled = false;
    if (!SaveFeed(selected_, std::move(settings))) return;
    feed.resumePending = false;
    feed.route.SetSource(0);
    ReleasePreview();
    const bool shared = std::ranges::any_of(feeds_, [&](const auto& other) {
        return other.get() != &feed && other->capture == feed.capture;
    });
    if (shared) feed.capture.reset();
    else feed.capture->Stop();
}

CaptureStatus App::Status(const Feed& feed) const {
    return feed.capture ? feed.capture->Status() : CaptureStatus{CaptureState::Idle, feed.error, {}, 0};
}

void App::Tick() {
    PollUpdates();
    if (!IsWindow(hwnd_)) return;
    if (fullscreen_ && controlsVisible_ && GetTickCount64() >= controlsUntil_ && !GetCapture()) {
        POINT mouse{};
        GetCursorPos(&mouse);
        ScreenToClient(hwnd_, &mouse);
        if (!PtInRect(&playerBar_, mouse)) ShowPlayerControls(false);
    }
    if (GetTickCount64() - lastRegistryCheck_ >= 750) {
        lastRegistryCheck_ = GetTickCount64();
        if (!closing_) RefreshRegistration();
    }
    for (auto& feed : feeds_) {
        if (!feed->capture || feed->capture->Active()) continue;
        feed->error = feed->capture->Status().error;
        feed->route.SetSource(0);
        feed->capture.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    std::erase_if(sessions_, [](const InputSession& session) { return !session.capture->Active(); });
    if (closing_ && sessions_.empty() &&
        !updateCheck_.valid() && !updateDownload_.valid() &&
        (!setupOperation_.valid() || setupOperation_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) &&
        (!scan_.valid() || scan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
        DestroyWindow(hwnd_);
        return;
    }
    if (!closing_) {
        if (GetTickCount64() - lastDeviceCheck_ >= 5000 &&
            std::ranges::any_of(feeds_, [&](const auto& item) {
                return item->resumePending && !Connected(item->saved.input);
            })) LoadDevices();
        PollModes();
        QueueModeScan();
        for (Channel channel = 0; channel < feeds_.size(); ++channel) {
            if (feeds_[channel]->resumePending) StartFeed(channel, true);
        }
    }
    UpdateMonitor();
    if (feeds_.empty()) return;
    auto& feed = Selected();
    bool redraw = false;
    bool sidebar = false;
    for (auto& item : feeds_) {
        const auto state = Status(*item);
        if (state == item->shown) continue;
        item->shown = state;
        sidebar = true;
        if (item.get() == &feed) redraw = true;
    }
    if ((!PreviewEvent() || Status(feed).state != CaptureState::Live) && (gpuActive_ || !preview_.empty())) {
        ReleasePreview();
        redraw = true;
    }
    UpdateControls();
    if (redraw && !IsIconic(hwnd_)) InvalidateRect(hwnd_, fullscreen_ ? &previewRect_ : &main_, FALSE);
    if (sidebar) {
        for (const auto button : outputButtons_) if (IsWindowVisible(button)) InvalidateRect(button, nullptr, FALSE);
    }
}

HANDLE App::PreviewEvent() const {
    if (feeds_.empty() || page_ != Page::Overview || (!showPreview_ && !fullscreen_) ||
        closing_ || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) return nullptr;
    const auto& feed = Selected();
    return feed.capture ? feed.capture->FrameReady() : nullptr;
}

void App::TickPreview() {
    if (!PreviewEvent() || watched_ != Selected().capture || Status(Selected()).state != CaptureState::Live) return;
    const auto* frame = frames_->Take();
    if (!frame) return;
    if (videoWindow_ && GetTickCount64() >= retryRendererAt_) {
        const auto hr = renderer_.Present(videoWindow_, *frame, fullscreen_ && gameMode_);
        if (SUCCEEDED(hr)) {
            if (!gpuActive_) {
                gpuActive_ = true;
                preview_.clear();
                ShowWindow(videoWindow_, SW_SHOWNA);
            }
            return;
        }
        renderer_.Reset();
        gpuActive_ = false;
        ShowWindow(videoWindow_, SW_HIDE);
        retryRendererAt_ = GetTickCount64() + 10000;
    }
    const int roomWidth = previewRect_.right - previewRect_.left - (fullscreen_ ? 0 : 4);
    const int roomHeight = previewRect_.bottom - previewRect_.top - (fullscreen_ ? 0 : 4);
    const auto [width, height] = frame->size;
    const double fit = std::min({1.0, double(roomWidth) / width, double(roomHeight) / height});
    if (fit <= 0.0) return;
    previewSize_ = {std::max(1, int(width * fit)), std::max(1, int(height * fit))};
    MakePreview(*frame, previewSize_, preview_);
    InvalidateRect(hwnd_, &previewRect_, FALSE);
}

void App::ReleasePreview() {
    if (gpuActive_) {
        ShowWindow(videoWindow_, SW_HIDE);
        renderer_.Reset();
        gpuActive_ = false;
    }
    if (watched_) watched_->SetPreview(nullptr);
    watched_.reset();
    frames_.reset();
    std::vector<DWORD>().swap(preview_);
}

void App::UpdateControls() {
    if (fullscreen_ && controlsVisible_) UpdateGameButton();
    EnableWindow(fullscreenButton_, fullscreen_ || (!closing_ && !feeds_.empty()));
    if (feeds_.empty()) {
        for (auto combo : combos_) EnableWindow(combo, FALSE);
        EnableWindow(action_, FALSE);
        return;
    }
    const auto& feed = Selected();
    const auto state = Status(feed).state;
    const bool active = state != CaptureState::Idle;
    const auto* modes = ModesFor(feed.saved.input);
    const bool canStart = Connected(feed.saved.input) && modes && !modes->modes.empty();
    for (unsigned i = 0; i < combos_.size(); ++i) EnableWindow(combos_[i], !active && !closing_ && (i == 0 || canStart));
    const bool waiting = AwaitingInput(feed);
    EnableWindow(action_, !closing_ && (active ? state != CaptureState::Stopping : canStart || waiting));
    SetCaption(action_, state == CaptureState::Stopping ? Tr(Msg::StoppingCamera) :
        active ? Tr(Msg::StopCamera) : waiting ? Tr(Msg::CancelResume) : Tr(Msg::StartCamera));
}

void App::DrawTextLine(HDC dc, RECT rect, Font font, const std::wstring& text, COLORREF color, UINT align) const {
    const auto previous = SelectObject(dc, fonts_[font]);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect,
        align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

void App::DrawCombo(HWND hwnd, HDC dc) {
    RECT rect{};
    GetClientRect(hwnd, &rect);
    const bool enabled = IsWindowEnabled(hwnd);
    Fill(dc, rect, Panel);
    Rounded(dc, rect, S(9), enabled ? Field : Panel, GetFocus() == hwnd ? Cyan : Border);
    const auto index = SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
    if (index != CB_ERR) {
        const auto font = hwnd == languagePicker_ && index == static_cast<LRESULT>(Language::ChineseSimplified) ? ChineseBody : Body;
        DrawTextLine(dc, {rect.left + S(11), rect.top, rect.right - S(34), rect.bottom}, font,
            ItemText(hwnd, static_cast<UINT>(index)), enabled ? Foreground : Muted);
    }
    const int x = rect.right - S(18), y = (rect.top + rect.bottom) / 2;
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, Muted);
    MoveToEx(dc, x - S(4), y - S(2), nullptr);
    LineTo(dc, x, y + S(2));
    LineTo(dc, x + S(5), y - S(3));
    SelectObject(dc, pen);
}

void App::DrawControl(const DRAWITEMSTRUCT& item) {
    RECT rect = item.rcItem;
    if (item.CtlID == PlayerBackground) {
        Fill(item.hDC, rect, Panel);
        const int saved = SaveDC(item.hDC);
        OffsetViewportOrgEx(item.hDC, -playerBar_.left, -playerBar_.top, nullptr);
        DrawPlayerControls(item.hDC);
        RestoreDC(item.hDC, saved);
        return;
    }
    if (item.CtlID == AudioNotice) {
        Fill(item.hDC, rect, Panel);
        DrawTextLine(item.hDC, rect, Small, Tr(audioError_ ? Msg::AudioFailed : Msg::ChooseAudio), Warning, DT_CENTER);
        return;
    }
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool enabled = (item.itemState & ODS_DISABLED) == 0;
    if (item.CtlID >= NavOverview && item.CtlID <= NavSettings) {
        Fill(item.hDC, rect, Sidebar);
        const unsigned index = item.CtlID - NavOverview;
        const bool current = static_cast<Page>(index) == page_;
        if (current || selected) {
            Rounded(item.hDC, rect, S(11), Panel, Panel);
            if (current) Rounded(item.hDC, {rect.left, rect.top, rect.left + S(4), rect.bottom}, S(4), Cyan, Cyan);
        }
        const int center = (rect.top + rect.bottom) / 2;
        brand_.Draw(item.hDC, Pages[index].icon, {rect.left + S(14), center - S(11), rect.left + S(36), center + S(11)},
            current ? 255 : 177);
        DrawTextLine(item.hDC, {rect.left + S(49), rect.top, rect.right - S(9), rect.bottom},
            current ? Strong : Body, Tr(Pages[index].name), current ? Foreground : Muted);
    } else if (item.CtlID >= OutputButton && item.CtlID < OutputButton + MaxCameraCount) {
        Fill(item.hDC, rect, Panel);
        const unsigned index = item.CtlID - OutputButton;
        if (index >= feeds_.size()) return;
        const bool current = index == selected_;
        const auto& feed = *feeds_[index];
        Rounded(item.hDC, rect, S(9), current || selected ? RGB(19, 40, 57) : Field,
            current ? Cyan : Border);
        const int center = (rect.top + rect.bottom) / 2;
        const auto badge = StatusBadge(Status(feed).state);
        Dot(item.hDC, rect.left + S(10), center - S(3), S(6), badge.color);
        if (page_ == Page::Cameras) {
            DrawTextLine(item.hDC, {rect.left + S(24), rect.top + S(3), rect.right - S(10), center + S(2)},
                Strong, feed.name, Foreground);
            const auto device = std::ranges::find(devices_, feed.saved.input, &Device::id);
            const auto detail = std::wstring(badge.label) + L" · " +
                (device == devices_.end() ? Tr(Msg::NoInputConnected) : device->name.c_str());
            DrawTextLine(item.hDC, {rect.left + S(24), center + S(2), rect.right - S(10), rect.bottom - S(3)},
                Small, detail, Muted);
        } else {
            DrawTextLine(item.hDC, {rect.left + S(24), rect.top, rect.right - S(10), rect.bottom},
                current ? Strong : Body, feed.name, Foreground);
        }
    } else if (item.CtlType == ODT_COMBOBOX) {
        Fill(item.hDC, rect, selected ? RGB(26, 52, 72) : Field);
        if (item.itemID == UINT_MAX) return;
        rect.left += S(10);
        const auto font = item.CtlID == LanguageChoice && item.itemID == static_cast<UINT>(Language::ChineseSimplified)
            ? ChineseBody : Body;
        DrawTextLine(item.hDC, rect, font, ItemText(item.hwndItem, item.itemID), Foreground);
    } else {
        const bool primary = item.CtlID == RunFeed && !feeds_.empty() && Status(Selected()).state == CaptureState::Idle;
        const bool onPanel = item.CtlID != AddCamera && item.CtlID != Refresh;
        Fill(item.hDC, rect, onPanel ? Panel : Background);
        if (enabled && primary && !selected) GradientButton(item.hDC, rect, S(10));
        else {
            const COLORREF fill = enabled && primary ? Cyan : selected ? Border : Field;
            Rounded(item.hDC, rect, S(9), fill, focused ? Cyan : Border);
        }
        wchar_t caption[120];
        GetWindowTextW(item.hwndItem, caption, ARRAYSIZE(caption));
        const bool toggleOn = (item.CtlID == ToggleGame && gameMode_) ||
            ((item.CtlID == ToggleStartup || item.CtlID == ToggleTray) && wcscmp(caption, Tr(Msg::On)) == 0);
        const bool removing = item.CtlID >= RemoveButton && item.CtlID < RemoveButton + MaxCameraCount;
        const COLORREF text = !enabled ? Muted : primary ? Preview : removing ? Error :
            item.CtlID == Setup || toggleOn ? Cyan : Foreground;
        const int icon = item.CtlID == Refresh ? BRAND_REFRESH : item.CtlID == TogglePreview ? BRAND_PREVIEW :
            item.CtlID == RunFeed ? (primary ? BRAND_PLAY : BRAND_STOP) : 0;
        auto label = rect;
        if (icon && !(primary && enabled)) {
            const int y = (rect.top + rect.bottom) / 2;
            brand_.Draw(item.hDC, icon, {rect.left + S(10), y - S(8), rect.left + S(26), y + S(8)}, enabled ? 225 : 130);
            label.left += S(22);
        }
        DrawTextLine(item.hDC, label, Strong, removing ? Tr(Msg::RemoveCamera) : caption, text, DT_CENTER);
    }
    if (focused && enabled) {
        InflateRect(&rect, -S(4), -S(4));
        DrawFocusRect(item.hDC, &rect);
    }
}

void App::Paint() {
    PAINTSTRUCT paint{};
    const auto target = BeginPaint(hwnd_, &paint);
    RECT client{};
    GetClientRect(hwnd_, &client);
    const auto dc = CreateCompatibleDC(target);
    const auto bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
    if (dc && bitmap) {
        const auto previous = SelectObject(dc, bitmap);
        IntersectClipRect(dc, paint.rcPaint.left, paint.rcPaint.top, paint.rcPaint.right, paint.rcPaint.bottom);
        Render(dc, client);
        BitBlt(target, paint.rcPaint.left, paint.rcPaint.top, paint.rcPaint.right - paint.rcPaint.left,
            paint.rcPaint.bottom - paint.rcPaint.top, dc, paint.rcPaint.left, paint.rcPaint.top, SRCCOPY);
        SelectObject(dc, previous);
    } else {
        Render(target, client);
    }
    if (dc) DeleteDC(dc);
    if (bitmap) DeleteObject(bitmap);
    EndPaint(hwnd_, &paint);
}

void App::Render(HDC dc, RECT client) {
    if (fullscreen_) {
        DrawPreview(dc, feeds_.empty() ? CaptureStatus{} : Status(Selected()));
        return;
    }
    Fill(dc, client, Background);
    Fill(dc, side_, Sidebar);
    const RECT logo{S(10), S(18), side_.right - S(10), S(88)};
    if (!brand_.Draw(dc, BRAND_LOGO, logo)) DrawTextLine(dc, logo, Strong, ProductName, Foreground);
    const auto& page = Pages[static_cast<unsigned>(page_)];
    const int headerRight = main_.right - (page_ == Page::Sources || page_ == Page::Cameras ? S(175) : 0);
    DrawTextLine(dc, {main_.left, S(31), headerRight, S(79)}, Title, Tr(page.name), Foreground);
    DrawTextLine(dc, {main_.left, S(84), headerRight, S(108)}, Body, Tr(page.description), Muted);

    switch (page_) {
    case Page::Overview: RenderOverview(dc); break;
    case Page::Sources: RenderSources(dc); break;
    case Page::Cameras: RenderCameras(dc); break;
    case Page::Settings: RenderSettings(dc); break;
    }
}

void App::RenderOverview(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    Rounded(dc, secondary_, S(18), Panel, Border);
    DrawTextLine(dc, {primary_.left + S(21), primary_.top + S(14), primary_.right - S(164), primary_.top + S(52)},
        Heading, Tr(Msg::Preview), Foreground);
    DrawPreview(dc, feeds_.empty() ? CaptureStatus{} : Status(Selected()));
    DrawPlayerControls(dc);
    DrawTextLine(dc, {primary_.left + S(21), primary_.bottom - S(64), primary_.left + S(139), primary_.bottom - S(22)},
        Body, Tr(Msg::AudioSource), Foreground);
    RenderOutput(dc, true);
    const int y = main_.bottom + S(16);
    brand_.Draw(dc, BRAND_LINK, {main_.left, y + S(4), main_.left + S(16), y + S(20)}, 175);
    DrawTextLine(dc, {main_.left + S(25), y, main_.right, y + S(25)}, Small,
        Ready() ? (feeds_.empty() ? L"" : Tr(Msg::PickInApps)) : Tr(Msg::InstallToUse),
        Muted);
}

void App::RenderSources(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    Rounded(dc, secondary_, S(18), Panel, Border);
    const int left = primary_.left + S(21), right = primary_.right - S(21), top = primary_.top;
    DrawTextLine(dc, {left, top + S(16), right, top + S(54)}, Heading, Tr(Msg::CaptureSettings), Foreground);
    if (!feeds_.empty()) {
        const auto& feed = Selected();
        const auto detail = feed.capture ? Tr(Msg::StopToChange) : FeedDetail(feed);
        DrawTextLine(dc, {left, top + S(296), right, top + S(326)}, Small, detail,
            FAILED(Status(feed).error) ? Warning : Muted);
    }

    const int x = secondary_.left + S(21), edge = secondary_.right - S(21);
    DrawTextLine(dc, {x, top + S(16), edge, top + S(54)}, Heading, Tr(Msg::SelectedCamera), Foreground);
    DrawTextLine(dc, {x, top + S(61), edge, top + S(82)}, Strong, Tr(Msg::Output), Foreground);
    if (feeds_.empty()) {
        DrawTextLine(dc, {x, outputEnd_, edge, outputEnd_ + S(28)}, Body, Tr(Msg::NoVirtualCameras), Muted);
        return;
    }
    const auto& feed = Selected();
    const int base = outputEnd_ + S(15);
    Fill(dc, {x, base, edge, base + 1}, Border);
    DrawTextLine(dc, {x, base + S(18), edge, base + S(45)}, Strong, Tr(Msg::DeviceCapabilities), Foreground);
    const auto* scan = ModesFor(feed.saved.input);
    const auto available = FAILED(enumeration_) ? Tr(Msg::EnumerationFailed) : !Connected(feed.saved.input) ? Tr(Msg::SelectConnected) :
        !scan ? Tr(Msg::ReadingSupported) : FAILED(scan->result) ? Tr(Msg::CannotReadModes) :
        Display(Msg::SupportedModes, scan->modes.size());
    DrawTextLine(dc, {x, base + S(49), edge, base + S(76)}, Body, available, Muted);
    DrawTextLine(dc, {x, base + S(90), edge, base + S(116)}, Small,
        Tr(Msg::WindowsModes), Muted);
}

void App::RenderCameras(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    Rounded(dc, secondary_, S(18), Panel, Border);
    const int left = primary_.left + S(21), right = primary_.right - S(21), top = primary_.top;
    DrawTextLine(dc, {left, top + S(14), right, top + S(52)}, Heading, Tr(Msg::CameraOutputs), Foreground);
    Fill(dc, {left, top + S(59), right, top + S(60)}, Border);
    if (Ready() && feeds_.size() == 1) {
        DrawTextLine(dc, {left, outputEnd_, right, outputEnd_ + S(30)}, Small, Tr(Msg::KeepOneCamera), Muted);
    }
    RenderOutput(dc, false);
}

void App::RenderSettings(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    const int left = primary_.left + S(22), right = primary_.right - S(22), top = primary_.top;
    DrawTextLine(dc, {left, top + S(15), right, top + S(53)}, Heading, Tr(Msg::AppSettings), Foreground);
    for (const int separator : {65, 136, 207, 278, 349, 420}) Fill(dc, {left, top + S(separator), right, top + S(separator) + 1}, Border);

    DrawTextLine(dc, {left, top + S(74), right - S(189), top + S(100)}, Strong, Tr(Msg::LivePreview), Foreground);
    DrawTextLine(dc, {left, top + S(101), right - S(189), top + S(125)}, Small,
        Tr(Msg::LivePreviewHint), Muted);
    DrawTextLine(dc, {left, top + S(145), right - S(118), top + S(171)}, Strong, Tr(Msg::Startup), Foreground);
    DrawTextLine(dc, {left, top + S(172), right - S(118), top + S(196)}, Small, Tr(Msg::StartupHint), Muted);
    DrawTextLine(dc, {left, top + S(216), right - S(118), top + S(242)}, Strong, Tr(Msg::Tray), Foreground);
    DrawTextLine(dc, {left, top + S(243), right - S(118), top + S(267)}, Small, Tr(Msg::TrayHint), Muted);
    DrawTextLine(dc, {left, top + S(287), right - S(198), top + S(313)}, Strong, Tr(Msg::Language), Foreground);
    DrawTextLine(dc, {left, top + S(314), right - S(198), top + S(338)}, Small, Tr(Msg::LanguageHint), Muted);
    DrawTextLine(dc, {left, top + S(358), right - S(232), top + S(384)}, Strong, Tr(Msg::WindowsSetup), Foreground);
    const auto setupStatus = Ready() ? Display(Msg::InstalledCameras, static_cast<unsigned>(registered_.count())) :
        registered_.any() ? Tr(Msg::UpdateNeeded) : Tr(Msg::SetupNeeded);
    DrawTextLine(dc, {left, top + S(385), right - S(232), top + S(409)}, Small, setupStatus, Ready() ? Live : Warning);
    DrawTextLine(dc, {left, top + S(429), right - S(216), top + S(455)}, Strong, Tr(Msg::SoftwareUpdates), Foreground);
    const auto installedVersion = Display(Msg::Version, AppVersion);
    DrawTextLine(dc, {left, top + S(456), right - S(216), top + S(480)}, Small,
        updateStatus_ == Msg::Version ? installedVersion : Tr(updateStatus_), Muted);
}

void App::RenderOutput(HDC dc, bool picker) {
    const int left = secondary_.left + S(21), right = secondary_.right - S(21), top = secondary_.top;
    DrawTextLine(dc, {left, top + S(14), right, top + S(52)}, Heading, Tr(Msg::VirtualCamera), Foreground);
    if (feeds_.empty()) {
        const int y = picker ? outputEnd_ : top + S(65);
        DrawTextLine(dc, {left, y, right, y + S(28)}, Body, Tr(Msg::NoVirtualCameras), Muted);
        return;
    }
    const auto& feed = Selected();
    const auto status = Status(feed);
    const auto badge = StatusBadge(status.state);
    Rounded(dc, {left, top + S(66), right, top + S(102)}, S(9), Field, Field);
    Dot(dc, left + S(12), top + S(81), S(7), badge.color);
    DrawTextLine(dc, {left + S(28), top + S(66), right - S(9), top + S(102)}, Body, badge.label, badge.color);
    DrawTextLine(dc, {left, top + S(114), right, top + S(140)}, Strong, Tr(Msg::Output), Foreground);
    if (!picker) DrawTextLine(dc, {left, top + S(150), right, top + S(180)}, Body, feed.name, Muted);

    const int details = picker ? outputEnd_ + S(65) : top + S(303);
    Fill(dc, {left, details, right, details + 1}, Border);
    const auto mode = DisplayedMode();
    const auto profile = SizeText(mode.size) + L"  ·  " + RateText(FramesPerSecond(mode));
    DrawTextLine(dc, {left, details + S(11), right, details + S(32)}, Small, profile, Muted);
    DrawTextLine(dc, {left, details + S(36), right, details + S(59)}, Small, FeedDetail(feed),
        FAILED(status.error) ? Warning : Muted);
}

std::wstring App::FeedDetail(const Feed& feed) const {
    const auto status = Status(feed);
    if (status.state == CaptureState::Live) {
        const auto size = SizeText(status.size);
        auto detail = status.fps ? Display(Msg::InputMode, size.c_str(), RateText(status.fps).c_str())
                                 : Display(Msg::InputSize, size.c_str());
        if (std::ranges::count_if(feeds_, [&](const auto& other) { return other->capture == feed.capture; }) > 1) {
            detail += std::wstring(L"  ·  ") + Tr(Msg::SharedInput);
        }
        return detail;
    }
    if (FAILED(status.error)) return ErrorText(status.error);
    const auto* scan = ModesFor(feed.saved.input);
    if (scan && FAILED(scan->result)) return Tr(Msg::ReleaseDevice);
    if (feed.resumePending && !Connected(feed.saved.input)) return Tr(Msg::WaitingSaved);
    if (feed.resumePending && scan && std::ranges::find(scan->modes, ModeOf(feed.saved.profile)) == scan->modes.end()) {
        return Tr(Msg::SavedUnavailable);
    }
    if (status.state != CaptureState::Idle) return Tr(Msg::WaitingDevice);
    if (feed.saved.input.empty()) return Tr(Msg::NoSource);
    return FormatNames[static_cast<unsigned>(feed.saved.profile.format)];
}

void App::DrawPreview(HDC dc, CaptureStatus status) {
    if (gpuActive_) return;
    const RECT surface = previewRect_;
    if (fullscreen_) Fill(dc, surface, RGB(0, 0, 0));
    else Rounded(dc, surface, S(13), Preview, Preview);
    if (!showPreview_ && !fullscreen_) {
        DrawTextLine(dc, surface, Body, Tr(Msg::PreviewHidden), Muted, DT_CENTER);
        return;
    }
    if (preview_.empty()) {
        const int x = (surface.left + surface.right) / 2, y = (surface.top + surface.bottom) / 2;
        brand_.Draw(dc, BRAND_FRAME, {x - S(138), y - S(94), x + S(138), y + S(94)}, 91);
        brand_.Draw(dc, BRAND_CAMERA, {x - S(23), y - S(33), x + S(23), y + S(13)}, 178);
        const auto hint = feeds_.empty() ? Tr(Msg::NoVirtualCameras) : Selected().saved.input.empty() ? Tr(Msg::NoVideoSource) :
            status.state == CaptureState::Idle ? Tr(Msg::CameraInactive) : Tr(Msg::WaitingVideo);
        DrawTextLine(dc, {surface.left, y + S(24), surface.right, y + S(48)}, Body, hint, Muted, DT_CENTER);
        return;
    }

    const auto [width, height] = previewSize_;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, HALFTONE);
    const int clip = SaveDC(dc);
    int displayWidth = width, displayHeight = height;
    if (fullscreen_) {
        const auto scale = std::min(double(surface.right) / width, double(surface.bottom) / height);
        displayWidth = int(width * scale + 0.5);
        displayHeight = int(height * scale + 0.5);
    } else IntersectClipRect(dc, surface.left + 1, surface.top + 1, surface.right - 1, surface.bottom - 1);
    StretchDIBits(dc, (surface.left + surface.right - displayWidth) / 2, (surface.top + surface.bottom - displayHeight) / 2,
        displayWidth, displayHeight, 0, 0, width, height, preview_.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
    RestoreDC(dc, clip);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SelectLanguage(ReadLanguage());
    const HANDLE lock = CreateMutexW(nullptr, FALSE, AppMutex);
    if (!lock) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        const HWND previous = FindWindowW(WindowClass, nullptr);
        if (previous) {
            ShowWindow(previous, SW_RESTORE);
            SetForegroundWindow(previous);
        }
        CloseHandle(lock);
        return 0;
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const HRESULT media = SUCCEEDED(com) ? MFStartup(MF_VERSION) : com;
    int result = 1;
    if (SUCCEEDED(media)) {
        MigrateStartupName();
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
        InitCommonControlsEx(&controls);
        {
            App app(instance);
            if (app.Create(show)) result = app.Run();
        }
        MFShutdown();
    } else {
        MessageBoxW(nullptr, Tr(Msg::MediaFailed), ProductName, MB_OK | MB_ICONERROR);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    CloseHandle(lock);
    return result;
}
