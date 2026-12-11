#include "capture.h"
#include "workspace_theme.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <mfapi.h>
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
enum ControlId { CameraList = 100, AddCamera, Refresh, Setup, RunFeed, SourceChoice, ResolutionChoice, RateChoice, FormatChoice,
    Rename, TogglePreview, ToggleStartup, CameraChoice, NavOverview, NavSources, NavCameras, NavSettings,
    ToggleTray, TrayOpen, TrayExit, LanguageChoice };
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
    explicit Feed(Channel channel) : route(channel), reader(channel), saved(ReadCameraSettings(channel)),
        name(ReadCameraName(channel)), resumePending(saved.enabled) {}
    OutputRoute route;
    VideoReader reader;
    CameraSettings saved;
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

std::wstring QuoteArgument(const std::wstring& value) {
    std::wstring quoted = L"\"";
    size_t slashes{};
    for (const auto c : value) {
        if (c == L'\\') {
            ++slashes;
        } else {
            quoted.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            quoted += c;
            slashes = 0;
        }
    }
    quoted.append(slashes * 2, L'\\');
    return quoted + L'"';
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
    bool Ready() const { return installed_ >= DefaultCameraCount && protocol_ == CameraProtocol; }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK ComboProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context);
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam);
    HWND Control(const wchar_t* type, const wchar_t* caption, DWORD style, int id);
    HWND Button(const wchar_t* caption, int id) { return Control(WC_BUTTONW, caption, BS_OWNERDRAW | WS_TABSTOP, id); }
    void CreateControls();
    void MakeResources();
    void ChangeLanguage();
    void Layout();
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
    void OpenSetup(unsigned count, bool adding);
    void LaunchSetup(const std::wstring& parameters);
    void RenameFeed();
    bool SaveFeed(Channel channel, CameraSettings settings);
    void StartFeed(Channel channel, bool restoring);
    void StopFeed();
    CaptureStatus Status(const Feed& feed) const;
    void Tick();
    void TickPreview();
    void ReleasePreview();
    void UpdateControls();
    void DrawTextLine(HDC dc, RECT rect, Font font, const std::wstring& text, COLORREF color, UINT align = DT_LEFT) const;
    void DrawCombo(HWND hwnd, HDC dc);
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
    HWND hwnd_{}, refresh_{}, list_{}, add_{}, action_{}, setup_{};
    HWND rename_{}, previewToggle_{}, startupToggle_{}, trayToggle_{}, cameraPicker_{}, languagePicker_{};
    std::array<HWND, 4> combos_{}, labels_{};
    std::array<HWND, std::size(Pages)> navigation_{};
    HANDLE setupProcess_{};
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
    Frame frame_;
    std::vector<DWORD> preview_;
    Size previewSize_{};
    Channel selected_{};
    Channel requestedCamera_{MaxCameraCount};
    unsigned installed_{};
    DWORD protocol_{};
    HRESULT enumeration_{S_OK};
    ULONGLONG lastRegistryCheck_{};
    ULONGLONG lastDeviceCheck_{};
    bool closing_{};
    bool showPreview_{PreviewEnabled()};
    bool keepInTray_{KeepInTray()};
    bool trayIconVisible_{};
    bool previewTimer_{};
    Page page_{Page::Overview};
};

App::~App() {
    for (auto font : fonts_) if (font) DeleteObject(font);
    if (setupProcess_) CloseHandle(setupProcess_);
}

bool App::Create(int show) {
    WNDCLASSEXW window{};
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
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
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
        RECT client{0, 0, S(960), S(640)};
        AdjustWindowRectExForDpi(&client, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
        auto& size = reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize;
        size = {client.right - client.left, client.bottom - client.top};
        return 0;
    }
    case WM_SIZE: if (wparam != SIZE_MINIMIZED && list_) Layout(); return 0;
    case WM_DEVICECHANGE:
        if (wparam == DBT_DEVNODES_CHANGED) SetTimer(hwnd_, 2, 700, nullptr);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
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
        item.itemHeight = S(item.CtlID == CameraList ? 48 : 35);
        return TRUE;
    }
    case WM_DRAWITEM: DrawControl(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam)); return TRUE;
    case WM_COMMAND: Command(LOWORD(wparam), HIWORD(wparam)); return 0;
    case TrayMessage: TrayEvent(LOWORD(lparam)); return 0;
    case WM_TIMER:
        if (wparam == 2) {
            KillTimer(hwnd_, 2);
            if (!closing_) LoadDevices();
        } else if (wparam == 3) TickPreview();
        else Tick();
        return 0;
    case WM_CLOSE:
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
        KillTimer(hwnd_, 3);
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

void App::CreateControls() {
    for (unsigned i = 0; i < navigation_.size(); ++i) navigation_[i] = Button(Tr(Pages[i].name), NavOverview + i);
    refresh_ = Button(Tr(Msg::Refresh), Refresh);
    previewToggle_ = Button(showPreview_ ? Tr(Msg::HidePreview) : Tr(Msg::ShowPreview), TogglePreview);
    list_ = Control(WC_LISTBOXW, Tr(Msg::Cameras), LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT |
        LBS_NOTIFY | WS_TABSTOP | WS_VSCROLL, CameraList);
    add_ = Button(Tr(Msg::AddCamera), AddCamera);
    startupToggle_ = Button(StartWithWindows() ? Tr(Msg::On) : Tr(Msg::Off), ToggleStartup);
    trayToggle_ = Button(keepInTray_ ? Tr(Msg::On) : Tr(Msg::Off), ToggleTray);
    const DWORD comboStyle = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP;
    cameraPicker_ = Control(WC_COMBOBOXW, L"", comboStyle, CameraChoice);
    SetWindowSubclass(cameraPicker_, ComboProc, 1, reinterpret_cast<DWORD_PTR>(this));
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
    setup_ = Button(Tr(Msg::InstallCameras), Setup);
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
    SendMessageW(cameraPicker_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(cameraPicker_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
    SendMessageW(cameraPicker_, CB_SETITEMHEIGHT, 0, S(36));
    SendMessageW(languagePicker_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(languagePicker_, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
    SendMessageW(languagePicker_, CB_SETITEMHEIGHT, 0, S(36));
    SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, S(60));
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
    const int top = S(132), bottom = client.bottom - S(65);
    side_ = {0, 0, S(248), client.bottom};
    main_ = {side_.right + S(34), top, client.right - S(29), bottom};
    const int rightWidth = std::clamp<int>((main_.right - main_.left) / 3, S(245), S(310));
    primary_ = {main_.left, top, main_.right - rightWidth - S(17), bottom};
    secondary_ = {main_.right - rightWidth, top, main_.right, bottom};
    for (int i = 0; i < std::ssize(navigation_); ++i) {
        MoveWindow(navigation_[i], S(16), S(121 + i * 58), side_.right - S(32), S(48), TRUE);
    }

    const bool overview = page_ == Page::Overview;
    const bool sources = page_ == Page::Sources;
    const bool cameras = page_ == Page::Cameras;
    const bool settings = page_ == Page::Settings;
    const auto visible = [](HWND control, bool show) { ShowWindow(control, show ? SW_SHOWNA : SW_HIDE); };
    visible(refresh_, sources);
    visible(list_, cameras);
    visible(add_, cameras);
    visible(rename_, cameras);
    visible(startupToggle_, settings);
    visible(trayToggle_, settings);
    visible(languagePicker_, settings);
    visible(previewToggle_, overview || settings);
    visible(cameraPicker_, overview || sources);
    visible(action_, overview || cameras);
    visible(setup_, ShowSetup());
    for (unsigned i = 0; i < combos_.size(); ++i) {
        visible(combos_[i], sources || (overview && i == 0));
        visible(labels_[i], sources || (overview && i == 0));
    }

    const int inset = S(21);
    const int left = primary_.left + inset, right = primary_.right - inset;
    const int outputLeft = secondary_.left + inset, outputRight = secondary_.right - inset;
    if (overview) {
        previewRect_ = {left, top + S(65), right, bottom - S(84)};
        MoveWindow(previewToggle_, right - S(131), top + S(18), S(131), S(31), TRUE);
        MoveWindow(labels_[0], left, bottom - S(60), S(120), S(40), TRUE);
        MoveWindow(combos_[0], left + S(122), bottom - S(64), right - left - S(122), S(235), TRUE);
        MoveWindow(cameraPicker_, outputLeft, top + S(149), outputRight - outputLeft, S(235), TRUE);
    }
    if (sources) {
        primary_.bottom = secondary_.bottom = std::min(bottom, top + S(365));
        MoveWindow(refresh_, main_.right - S(165), S(47), S(165), S(37), TRUE);
        MoveWindow(cameraPicker_, outputLeft, top + S(92), outputRight - outputLeft, S(235), TRUE);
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
        MoveWindow(list_, left, top + S(66), right - left, bottom - top - S(89), TRUE);
        MoveWindow(rename_, outputLeft, top + S(250), outputRight - outputLeft, S(36), TRUE);
    }
    if (overview || cameras) {
        MoveWindow(action_, outputLeft, top + S(202), outputRight - outputLeft, S(40), TRUE);
        MoveWindow(setup_, outputLeft, bottom - S(57), outputRight - outputLeft, S(36), TRUE);
    }
    if (settings) {
        primary_ = {main_.left, top, std::min<LONG>(main_.right, main_.left + S(855)), top + S(436)};
        const int edge = primary_.right - inset;
        MoveWindow(previewToggle_, edge - S(175), top + S(81), S(175), S(36), TRUE);
        MoveWindow(startupToggle_, edge - S(104), top + S(152), S(104), S(36), TRUE);
        MoveWindow(trayToggle_, edge - S(104), top + S(223), S(104), S(36), TRUE);
        MoveWindow(languagePicker_, edge - S(184), top + S(292), S(184), S(222), TRUE);
        MoveWindow(setup_, edge - S(218), top + S(365), S(218), S(36), TRUE);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::ShowPage(Page page) {
    if (page_ == page) return;
    if (page_ == Page::Overview) ReleasePreview();
    page_ = page;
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
    const unsigned installed = InstalledCameraCount();
    const DWORD protocol = InstalledProtocol();
    while (feeds_.size() < std::max(DefaultCameraCount, installed)) {
        const auto channel = static_cast<Channel>(feeds_.size());
        feeds_.push_back(std::make_unique<Feed>(channel));
        const auto& name = feeds_.back()->name;
        SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        AddCombo(cameraPicker_, name);
    }
    if (setupProcess_ && WaitForSingleObject(setupProcess_, 0) == WAIT_OBJECT_0) {
        CloseHandle(setupProcess_);
        setupProcess_ = nullptr;
        for (Channel channel = 0; channel < feeds_.size(); ++channel) {
            auto name = ReadCameraName(channel);
            if (name == feeds_[channel]->name) continue;
            feeds_[channel]->name = std::move(name);
            SendMessageW(list_, LB_DELETESTRING, channel, 0);
            SendMessageW(list_, LB_INSERTSTRING, channel, reinterpret_cast<LPARAM>(feeds_[channel]->name.c_str()));
            SendMessageW(cameraPicker_, CB_DELETESTRING, channel, 0);
            SendMessageW(cameraPicker_, CB_INSERTSTRING, channel, reinterpret_cast<LPARAM>(feeds_[channel]->name.c_str()));
        }
        SendMessageW(list_, LB_SETCURSEL, selected_, 0);
        SendMessageW(cameraPicker_, CB_SETCURSEL, selected_, 0);
        if (requestedCamera_ < installed && protocol == CameraProtocol) SelectFeed(requestedCamera_);
        requestedCamera_ = MaxCameraCount;
        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateRect(list_, nullptr, FALSE);
    }
    if (installed != installed_ || protocol != protocol_) InvalidateRect(hwnd_, nullptr, FALSE);
    installed_ = installed;
    protocol_ = protocol;
    if (SendMessageW(list_, LB_GETCURSEL, 0, 0) == LB_ERR) SelectFeed(0);
    ShowWindow(setup_, ShowSetup() ? SW_SHOWNA : SW_HIDE);
    EnableWindow(setup_, !setupProcess_ && !closing_);
    SetCaption(setup_, installed_ ? Tr(Msg::UpdateCameras) : Tr(Msg::InstallCameras));
    EnableWindow(add_, Ready() && installed_ < MaxCameraCount && !setupProcess_ && !closing_);
    EnableWindow(rename_, Ready() && selected_ < installed_ && !setupProcess_ && !closing_);
}

void App::LoadDevices() {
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

void App::LoadSourceChoice() {
    const auto& feed = Selected();
    auto input = combos_[0];
    SendMessageW(input, CB_RESETCONTENT, 0, 0);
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
    if (scan_.valid() || closing_) return;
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
    for (Channel channel = 0; channel < feeds_.size(); ++channel) {
        if (feeds_[channel]->saved.input == input && SUCCEEDED(scan.result)) SaveModes(channel, scan.modes);
    }
    scanned_.insert_or_assign(input, std::move(scan));
    if (Selected().saved.input == input) {
        LoadModeChoices();
        InvalidateRect(hwnd_, &main_, FALSE);
    }
}

void App::LoadModeChoices(const Size* chosen) {
    const auto& feed = Selected();
    auto preferred = ModeOf(feed.saved.profile);
    if (chosen) preferred.size = *chosen;
    resolutionChoices_.clear();
    rateChoices_.clear();
    SendMessageW(combos_[1], CB_RESETCONTENT, 0, 0);
    SendMessageW(combos_[2], CB_RESETCONTENT, 0, 0);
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
    if (channel != selected_) Selected().reader.Close();
    selected_ = channel;
    const auto& profile = Selected().saved.profile;
    SendMessageW(list_, LB_SETCURSEL, channel, 0);
    SendMessageW(cameraPicker_, CB_SETCURSEL, channel, 0);
    LoadSourceChoice();
    LoadModeChoices();
    SendMessageW(combos_[3], CB_SETCURSEL, std::ranges::find(Formats, profile.format) - std::begin(Formats), 0);
    preview_.clear();
    QueueModeScan();
    UpdateControls();
    EnableWindow(rename_, Ready() && selected_ < installed_ && !setupProcess_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::SaveChoice(int id) {
    auto& feed = Selected();
    if (feed.capture) return;
    const auto item = SendMessageW(combos_[id - SourceChoice], CB_GETCURSEL, 0, 0);
    if (item == CB_ERR) return;
    auto settings = feed.saved;
    if (id == SourceChoice) {
        const auto index = SendMessageW(combos_[0], CB_GETITEMDATA, item, 0);
        settings.input = index > 0 && static_cast<size_t>(index) <= devices_.size() ? devices_[index - 1].id : L"";
        if (SaveFeed(selected_, std::move(settings))) {
            const auto* modes = ModesFor(feed.saved.input);
            SaveModes(selected_, modes ? modes->modes : std::vector<VideoMode>{});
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
    if (id == CameraList && event == LBN_SELCHANGE) {
        const auto selection = SendMessageW(list_, LB_GETCURSEL, 0, 0);
        if (selection != LB_ERR) SelectFeed(static_cast<Channel>(selection));
    }
    if (id == CameraChoice && event == CBN_SELCHANGE) {
        const auto selection = SendMessageW(cameraPicker_, CB_GETCURSEL, 0, 0);
        if (selection != CB_ERR) SelectFeed(static_cast<Channel>(selection));
    }
    if (id == LanguageChoice && event == CBN_SELCHANGE) ChangeLanguage();
    if (id >= SourceChoice && id <= FormatChoice && event == CBN_SELCHANGE) SaveChoice(id);
    if (event != BN_CLICKED) return;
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
    if (id == Setup && !Ready()) OpenSetup(std::max(DefaultCameraCount, installed_), false);
    if (id == AddCamera && Ready() && installed_ < MaxCameraCount) OpenSetup(installed_ + 1, true);
    if (id == Rename && Ready() && selected_ < installed_) RenameFeed();
    if (id == TogglePreview) {
        const HRESULT saved = SavePreviewEnabled(!showPreview_);
        if (SUCCEEDED(saved)) {
            showPreview_ = !showPreview_;
            SetCaption(previewToggle_, showPreview_ ? Tr(Msg::HidePreview) : Tr(Msg::ShowPreview));
            if (!showPreview_) ReleasePreview();
        } else Selected().error = saved;
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == ToggleStartup) {
        const bool enable = !StartWithWindows();
        const HRESULT saved = SaveStartWithWindows(enable);
        if (SUCCEEDED(saved)) SetCaption(startupToggle_, enable ? Tr(Msg::On) : Tr(Msg::Off));
        else Selected().error = saved;
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == ToggleTray) {
        const HRESULT saved = SaveKeepInTray(!keepInTray_);
        if (SUCCEEDED(saved)) {
            keepInTray_ = !keepInTray_;
            SetCaption(trayToggle_, keepInTray_ ? Tr(Msg::On) : Tr(Msg::Off));
            if (keepInTray_) AddTrayIcon();
            else RemoveTrayIcon();
        } else Selected().error = saved;
        InvalidateRect(hwnd_, &main_, FALSE);
    }
    if (id == RunFeed) {
        if (Selected().capture) StopFeed();
        else if (AwaitingInput(Selected())) {
            auto settings = Selected().saved;
            settings.enabled = false;
            if (SaveFeed(selected_, std::move(settings))) Selected().resumePending = false;
        }
        else StartFeed(selected_, false);
        UpdateControls();
        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateRect(list_, nullptr, FALSE);
    }
}

void App::OpenSetup(unsigned count, bool adding) {
    LaunchSetup(L"/count " + std::to_wstring(count));
    if (setupProcess_) requestedCamera_ = adding ? count - 1 : MaxCameraCount;
}

void App::RenameFeed() {
    RenameRequest request{Selected().name, fonts_[Body]};
    if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(102), hwnd_, RenameDialog,
        reinterpret_cast<LPARAM>(&request)) != IDOK || request.name == Selected().name) return;
    LaunchSetup(L"/rename " + std::to_wstring(selected_ + 1) + L" " + QuoteArgument(request.name));
}

void App::LaunchSetup(const std::wstring& parameters) {
    if (setupProcess_) return;
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return;
    const auto setup = std::filesystem::path(executable).parent_path() / L"FoniasCameraSetup.exe";
    const auto localized = parameters + L" /lang " + std::to_wstring(static_cast<unsigned>(CurrentLanguage()));
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    launch.hwnd = hwnd_;
    launch.lpVerb = L"runas";
    launch.lpFile = setup.c_str();
    launch.lpParameters = localized.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&launch)) {
        setupProcess_ = launch.hProcess;
        EnableWindow(setup_, FALSE);
        EnableWindow(add_, FALSE);
        EnableWindow(rename_, FALSE);
    } else if (GetLastError() != ERROR_CANCELLED) {
        MessageBoxW(hwnd_, Tr(Msg::RunInstaller),
            Tr(Msg::SetupTitle), MB_OK | MB_ICONINFORMATION);
    }
}

bool App::SaveFeed(Channel channel, CameraSettings settings) {
    auto& feed = *feeds_[channel];
    feed.error = SaveCameraSettings(channel, settings);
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
    InvalidateRect(list_, nullptr, FALSE);
}

void App::StopFeed() {
    auto& feed = Selected();
    auto settings = feed.saved;
    settings.enabled = false;
    if (!SaveFeed(selected_, std::move(settings))) return;
    feed.resumePending = false;
    feed.route.SetSource(0);
    feed.reader.Close();
    preview_.clear();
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
    if (GetTickCount64() - lastRegistryCheck_ >= 750) {
        lastRegistryCheck_ = GetTickCount64();
        if (!closing_) RefreshRegistration();
    }
    for (auto& feed : feeds_) {
        if (!feed->capture || feed->capture->Active()) continue;
        feed->error = feed->capture->Status().error;
        feed->route.SetSource(0);
        feed->reader.Close();
        feed->capture.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateRect(list_, nullptr, FALSE);
    }
    std::erase_if(sessions_, [](const InputSession& session) { return !session.capture->Active(); });
    if (closing_ && sessions_.empty() && (!scan_.valid() || scan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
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
    const bool previewWanted = page_ == Page::Overview && showPreview_ && !closing_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) &&
        Status(feed).state == CaptureState::Live;
    if (previewWanted && !previewTimer_) previewTimer_ = SetTimer(hwnd_, 3, 33, nullptr) != 0;
    if (!previewWanted && previewTimer_) {
        KillTimer(hwnd_, 3);
        previewTimer_ = false;
        feed.reader.Close();
    }
    if (!previewWanted && !preview_.empty()) {
        preview_.clear();
        redraw = true;
    }
    UpdateControls();
    if (redraw && !IsIconic(hwnd_)) InvalidateRect(hwnd_, &main_, FALSE);
    if (sidebar && !IsIconic(hwnd_)) InvalidateRect(list_, nullptr, FALSE);
}

void App::TickPreview() {
    auto& feed = Selected();
    if (page_ != Page::Overview || !showPreview_ || closing_ || !IsWindowVisible(hwnd_) || IsIconic(hwnd_) ||
        Status(feed).state != CaptureState::Live || !feed.reader.Read(frame_)) return;
    const int roomWidth = previewRect_.right - previewRect_.left - 4;
    const int roomHeight = previewRect_.bottom - previewRect_.top - 4;
    const auto [width, height] = frame_.size;
    const double fit = std::min({1.0, double(roomWidth) / width, double(roomHeight) / height});
    if (fit <= 0.0) return;
    previewSize_ = {std::max(1, int(width * fit)), std::max(1, int(height * fit))};
    MakePreview(frame_, previewSize_, preview_);
    InvalidateRect(hwnd_, &previewRect_, FALSE);
}

void App::ReleasePreview() {
    Selected().reader.Close();
    frame_ = {};
    std::vector<DWORD>().swap(preview_);
}

void App::UpdateControls() {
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
    } else if (item.CtlType == ODT_LISTBOX) {
        Fill(item.hDC, rect, Panel);
        if (item.itemID >= feeds_.size()) return;
        InflateRect(&rect, -S(1), -S(2));
        Rounded(item.hDC, rect, S(9), selected ? RGB(19, 40, 57) : Panel, selected ? RGB(35, 107, 126) : Panel);
        const auto& feed = *feeds_[item.itemID];
        const auto badge = StatusBadge(Status(feed).state);
        const int center = (rect.top + rect.bottom) / 2;
        brand_.Draw(item.hDC, BRAND_VIRTUAL_CAMERA, {rect.left + S(12), center - S(11), rect.left + S(34), center + S(11)}, 215);
        DrawTextLine(item.hDC, {rect.left + S(46), rect.top + S(4), rect.right - S(90), center + S(3)}, Strong,
            feed.name, Foreground);
        const auto device = std::ranges::find(devices_, feed.saved.input, &Device::id);
        DrawTextLine(item.hDC, {rect.left + S(46), center + S(2), rect.right - S(90), rect.bottom - S(4)}, Small,
            device == devices_.end() ? Tr(Msg::NoInputConnected) : device->name, Muted);
        Dot(item.hDC, rect.right - S(75), center - S(3), S(6), badge.color);
        DrawTextLine(item.hDC, {rect.right - S(64), rect.top, rect.right - S(9), rect.bottom}, Small, badge.label, badge.color);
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
        const bool toggleOn = (item.CtlID == ToggleStartup || item.CtlID == ToggleTray) && wcscmp(caption, Tr(Msg::On)) == 0;
        const COLORREF text = !enabled ? Muted : primary ? Preview : item.CtlID == Setup || toggleOn ? Cyan : Foreground;
        const int icon = item.CtlID == Refresh ? BRAND_REFRESH : item.CtlID == TogglePreview ? BRAND_PREVIEW :
            item.CtlID == RunFeed ? (primary ? BRAND_PLAY : BRAND_STOP) : 0;
        auto label = rect;
        if (icon && !(primary && enabled)) {
            const int y = (rect.top + rect.bottom) / 2;
            brand_.Draw(item.hDC, icon, {rect.left + S(10), y - S(8), rect.left + S(26), y + S(8)}, enabled ? 225 : 130);
            label.left += S(22);
        }
        DrawTextLine(item.hDC, label, Strong, caption, text, DT_CENTER);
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
    Fill(dc, client, Background);
    Fill(dc, side_, Sidebar);
    const RECT logo{S(10), S(18), side_.right - S(10), S(88)};
    if (!brand_.Draw(dc, BRAND_LOGO, logo)) DrawTextLine(dc, logo, Strong, ProductName, Foreground);
    const auto& page = Pages[static_cast<unsigned>(page_)];
    const int headerRight = main_.right - (page_ == Page::Sources || page_ == Page::Cameras ? S(175) : 0);
    DrawTextLine(dc, {main_.left, S(31), headerRight, S(79)}, Title, Tr(page.name), Foreground);
    DrawTextLine(dc, {main_.left, S(84), headerRight, S(108)}, Body, Tr(page.description), Muted);

    if (feeds_.empty()) return;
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
    DrawPreview(dc, Status(Selected()));
    RenderOutput(dc, true);
    const int y = main_.bottom + S(16);
    brand_.Draw(dc, BRAND_LINK, {main_.left, y + S(4), main_.left + S(16), y + S(20)}, 175);
    DrawTextLine(dc, {main_.left + S(25), y, main_.right, y + S(25)}, Small,
        Ready() ? Tr(Msg::PickInApps) : Tr(Msg::InstallToUse),
        Muted);
}

void App::RenderSources(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    Rounded(dc, secondary_, S(18), Panel, Border);
    const int left = primary_.left + S(21), right = primary_.right - S(21), top = primary_.top;
    DrawTextLine(dc, {left, top + S(16), right, top + S(54)}, Heading, Tr(Msg::CaptureSettings), Foreground);
    const auto& feed = Selected();
    const auto detail = feed.capture ? Tr(Msg::StopToChange) : FeedDetail(feed);
    DrawTextLine(dc, {left, top + S(296), right, top + S(326)}, Small, detail,
        FAILED(Status(feed).error) ? Warning : Muted);

    const int x = secondary_.left + S(21), edge = secondary_.right - S(21);
    DrawTextLine(dc, {x, top + S(16), edge, top + S(54)}, Heading, Tr(Msg::SelectedCamera), Foreground);
    DrawTextLine(dc, {x, top + S(61), edge, top + S(82)}, Strong, Tr(Msg::VirtualCamera), Foreground);
    Fill(dc, {x, top + S(152), edge, top + S(153)}, Border);
    DrawTextLine(dc, {x, top + S(172), edge, top + S(199)}, Strong, Tr(Msg::DeviceCapabilities), Foreground);
    const auto* scan = ModesFor(feed.saved.input);
    const auto available = FAILED(enumeration_) ? Tr(Msg::EnumerationFailed) : !Connected(feed.saved.input) ? Tr(Msg::SelectConnected) :
        !scan ? Tr(Msg::ReadingSupported) : FAILED(scan->result) ? Tr(Msg::CannotReadModes) :
        Display(Msg::SupportedModes, scan->modes.size());
    DrawTextLine(dc, {x, top + S(203), edge, top + S(230)}, Body, available, Muted);
    DrawTextLine(dc, {x, top + S(244), edge, top + S(270)}, Small,
        Tr(Msg::WindowsModes), Muted);
}

void App::RenderCameras(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    Rounded(dc, secondary_, S(18), Panel, Border);
    const int left = primary_.left + S(21), right = primary_.right - S(21), top = primary_.top;
    DrawTextLine(dc, {left, top + S(14), right, top + S(52)}, Heading, Tr(Msg::CameraOutputs), Foreground);
    Fill(dc, {left, top + S(59), right, top + S(60)}, Border);
    RenderOutput(dc, false);
}

void App::RenderSettings(HDC dc) {
    Rounded(dc, primary_, S(18), Panel, Border);
    const int left = primary_.left + S(22), right = primary_.right - S(22), top = primary_.top;
    DrawTextLine(dc, {left, top + S(15), right, top + S(53)}, Heading, Tr(Msg::AppSettings), Foreground);
    for (const int separator : {65, 136, 207, 278, 349}) Fill(dc, {left, top + S(separator), right, top + S(separator) + 1}, Border);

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
    const auto setupStatus = Ready() ? Display(Msg::InstalledCameras, installed_) :
        installed_ ? Tr(Msg::UpdateNeeded) : Tr(Msg::SetupNeeded);
    DrawTextLine(dc, {left, top + S(385), right - S(232), top + S(409)}, Small, setupStatus, Ready() ? Live : Warning);
}

void App::RenderOutput(HDC dc, bool picker) {
    const auto& feed = Selected();
    const auto status = Status(feed);
    const auto badge = StatusBadge(status.state);
    const int left = secondary_.left + S(21), right = secondary_.right - S(21), top = secondary_.top;
    DrawTextLine(dc, {left, top + S(14), right, top + S(52)}, Heading, Tr(Msg::VirtualCamera), Foreground);
    Rounded(dc, {left, top + S(66), right, top + S(102)}, S(9), Field, Field);
    Dot(dc, left + S(12), top + S(81), S(7), badge.color);
    DrawTextLine(dc, {left + S(28), top + S(66), right - S(9), top + S(102)}, Body, badge.label, badge.color);
    DrawTextLine(dc, {left, top + S(114), right, top + S(140)}, Strong, Tr(Msg::Output), Foreground);
    if (!picker) DrawTextLine(dc, {left, top + S(150), right, top + S(180)}, Body, feed.name, Muted);

    const int details = top + S(picker ? 265 : 303);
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
    const RECT surface = previewRect_;
    Rounded(dc, surface, S(13), Preview, Preview);
    if (!showPreview_) {
        DrawTextLine(dc, surface, Body, Tr(Msg::PreviewHidden), Muted, DT_CENTER);
        return;
    }
    if (preview_.empty()) {
        const int x = (surface.left + surface.right) / 2, y = (surface.top + surface.bottom) / 2;
        brand_.Draw(dc, BRAND_FRAME, {x - S(138), y - S(94), x + S(138), y + S(94)}, 91);
        brand_.Draw(dc, BRAND_CAMERA, {x - S(23), y - S(33), x + S(23), y + S(13)}, 178);
        const auto hint = Selected().saved.input.empty() ? Tr(Msg::NoVideoSource) :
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
    IntersectClipRect(dc, surface.left + 1, surface.top + 1, surface.right - 1, surface.bottom - 1);
    StretchDIBits(dc, (surface.left + surface.right - width) / 2, (surface.top + surface.bottom - height) / 2,
        width, height, 0, 0, width, height, preview_.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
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
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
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
