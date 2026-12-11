#include "capture.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>

using namespace fonias;

namespace {

constexpr wchar_t WindowClass[] = L"FoniasCaptureUtility.Window";
constexpr COLORREF Background = RGB(15, 12, 23);
constexpr COLORREF Panel = RGB(24, 20, 35);
constexpr COLORREF Border = RGB(58, 47, 74);
constexpr COLORREF Field = RGB(34, 28, 49);
constexpr COLORREF Foreground = RGB(250, 245, 255);
constexpr COLORREF Muted = RGB(184, 170, 205);
constexpr COLORREF Lilac = RGB(201, 169, 255);
constexpr COLORREF Pink = RGB(249, 143, 208);
constexpr COLORREF Live = RGB(127, 231, 188);
constexpr COLORREF Warning = RGB(255, 197, 136);
constexpr Size PreviewSize{640, 360};

enum ControlId { CameraList = 100, AddCamera, Refresh, Setup, RunFeed, SourceChoice, ResolutionChoice, RateChoice, FormatChoice };
enum Font { Title, Heading, Body, Small, Strong };

struct Feed {
    explicit Feed(Channel channel) : route(channel), reader(channel), profile(ReadProfile(channel)), input(ReadInput(channel)) {}
    OutputRoute route;
    VideoReader reader;
    Profile profile;
    std::wstring input;
    std::shared_ptr<Capture> capture;
    HRESULT error{S_OK};
};

struct InputSession {
    std::wstring input;
    std::shared_ptr<Capture> capture;
};

struct Badge { const wchar_t* label; COLORREF color; };

Badge StatusBadge(CaptureState state) {
    switch (state) {
    case CaptureState::Live: return {L"Live", Live};
    case CaptureState::Opening: return {L"Opening", Warning};
    case CaptureState::Waiting: return {L"Retrying", Warning};
    case CaptureState::Stopping: return {L"Stopping", Muted};
    default: return {L"Standby", Muted};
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

std::wstring ErrorText(HRESULT result) {
    if (result == E_ACCESSDENIED) return L"Camera access denied. Check Windows privacy settings.";
    if (result == HRESULT_FROM_WIN32(ERROR_TIMEOUT)) return L"No video signal. Retrying…";
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY)) return L"The input is closing. Try again in a moment.";
    wchar_t code[16];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(result));
    return std::wstring(L"Could not use this input (") + code + L").";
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
    explicit App(HINSTANCE instance) : instance_(instance) {}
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
    void Layout();
    void RefreshRegistration();
    void LoadDevices();
    void LoadSourceChoice();
    void SelectFeed(Channel channel);
    void SaveChoice(int id);
    void Command(int id, int event);
    void OpenSetup(unsigned count, bool adding);
    void StartFeed();
    void StopFeed();
    CaptureStatus Status(const Feed& feed) const;
    void Tick();
    void UpdateControls();
    void DrawTextLine(HDC dc, RECT rect, Font font, const std::wstring& text, COLORREF color, UINT align = DT_LEFT) const;
    void DrawCombo(HWND hwnd, HDC dc);
    void DrawControl(const DRAWITEMSTRUCT& item);
    void Paint();
    void Render(HDC dc, RECT client);
    void RenderFeed(HDC dc);
    void DrawPreview(HDC dc, CaptureStatus status);

    HINSTANCE instance_;
    HWND hwnd_{}, refresh_{}, list_{}, add_{}, action_{}, setup_{};
    std::array<HWND, 4> combos_{}, labels_{};
    HICON logo_{};
    HANDLE setupProcess_{};
    UINT dpi_{96};
    std::array<HFONT, 5> fonts_{};
    RECT side_{}, main_{}, previewRect_{};
    std::vector<std::unique_ptr<Feed>> feeds_;
    std::vector<InputSession> sessions_;
    std::vector<Device> devices_;
    Frame frame_;
    std::vector<DWORD> preview_;
    Channel selected_{};
    Channel requestedCamera_{MaxCameraCount};
    unsigned installed_{};
    DWORD protocol_{};
    HRESULT enumeration_{S_OK};
    ULONGLONG lastRegistryCheck_{};
    bool closing_{};
};

App::~App() {
    for (auto font : fonts_) if (font) DeleteObject(font);
    if (logo_) DestroyIcon(logo_);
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
    dpi_ = GetDpiForSystem();
    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT rect{0, 0, S(1120), S(718)};
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, dpi_);
    hwnd_ = CreateWindowExW(0, WindowClass, L"Fonias Capture Utility", style, CW_USEDEFAULT, CW_USEDEFAULT,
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
    switch (message) {
    case WM_CREATE:
        CreateControls();
        RefreshRegistration();
        LoadDevices();
        SetTimer(hwnd_, 1, 120, nullptr);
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
        RECT client{0, 0, S(895), S(655)};
        AdjustWindowRectExForDpi(&client, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
        auto& size = reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize;
        size = {client.right - client.left, client.bottom - client.top};
        return 0;
    }
    case WM_SIZE: if (wparam != SIZE_MINIMIZED && list_) Layout(); return 0;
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
    case WM_TIMER: Tick(); return 0;
    case WM_CLOSE:
        closing_ = true;
        for (auto& feed : feeds_) feed->route.SetSource(0);
        for (auto& session : sessions_) session.capture->Stop();
        Tick();
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, 1);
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
    refresh_ = Button(L"Refresh inputs", Refresh);
    list_ = Control(WC_LISTBOXW, L"Virtual cameras", LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT |
        LBS_NOTIFY | WS_TABSTOP | WS_VSCROLL, CameraList);
    add_ = Button(L"+  Add camera", AddCamera);
    const wchar_t* labels[] = {L"&Capture device", L"&Resolution", L"Frame ra&te", L"Pixel &format"};
    for (unsigned i = 0; i < labels_.size(); ++i) {
        labels_[i] = Control(WC_STATICW, labels[i], SS_LEFT, 0);
        combos_[i] = Control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS |
            WS_VSCROLL | WS_TABSTOP, SourceChoice + i);
        SetWindowSubclass(combos_[i], ComboProc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    action_ = Button(L"Start feed", RunFeed);
    setup_ = Button(L"Install virtual cameras", Setup);
    MakeResources();
    for (const auto size : Resolutions) AddCombo(combos_[1], SizeText(size));
    for (const auto fps : FrameRates) AddCombo(combos_[2], std::to_wstring(fps) + L" fps");
    for (const auto name : FormatNames) AddCombo(combos_[3], name);
}

void App::MakeResources() {
    for (auto font : fonts_) if (font) DeleteObject(font);
    if (logo_) DestroyIcon(logo_);
    logo_ = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(101), IMAGE_ICON, S(68), S(68), LR_DEFAULTCOLOR));
    const int sizes[] = {38, 26, 15, 13, 15};
    const int weights[] = {FW_BOLD, FW_SEMIBOLD, FW_NORMAL, FW_NORMAL, FW_SEMIBOLD};
    for (unsigned i = 0; i < fonts_.size(); ++i) {
        fonts_[i] = CreateFontW(-S(sizes[i]), 0, 0, 0, weights[i], FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    }
    for (unsigned i = 0; i < combos_.size(); ++i) {
        SendMessageW(combos_[i], WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
        SendMessageW(labels_[i], WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Small]), TRUE);
        SendMessageW(combos_[i], CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(37));
        SendMessageW(combos_[i], CB_SETITEMHEIGHT, 0, S(35));
    }
    SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Body]), TRUE);
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, S(48));
}

void App::Layout() {
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int margin = S(27), top = S(113), bottom = client.bottom - S(83), sidebar = S(242);
    side_ = {margin, top, margin + sidebar, bottom};
    main_ = {side_.right + S(17), top, client.right - margin, bottom};
    MoveWindow(refresh_, client.right - margin - S(140), S(41), S(140), S(36), TRUE);
    MoveWindow(list_, side_.left + S(10), top + S(60), sidebar - S(20), bottom - top - S(122), TRUE);
    MoveWindow(add_, side_.left + S(15), bottom - S(49), sidebar - S(30), S(35), TRUE);
    MoveWindow(setup_, main_.right - S(190), bottom + S(22), S(190), S(36), TRUE);
    const int left = main_.left + S(21), right = main_.right - S(21);
    previewRect_ = {left, top + S(76), right, bottom - S(194)};
    const int sourceTop = bottom - S(181);
    MoveWindow(labels_[0], left, sourceTop, right - left, S(20), TRUE);
    MoveWindow(combos_[0], left, sourceTop + S(21), right - left, S(235), TRUE);
    const int fieldsTop = bottom - S(112), gap = S(13), width = (right - left - gap * 2) / 3;
    for (int i = 1; i <= 3; ++i) {
        const int x = left + (i - 1) * (width + gap);
        const int end = i == 3 ? right : x + width;
        MoveWindow(labels_[i], x, fieldsTop, end - x, S(20), TRUE);
        MoveWindow(combos_[i], x, fieldsTop + S(21), end - x, S(235), TRUE);
    }
    MoveWindow(action_, right - S(145), bottom - S(45), S(145), S(32), TRUE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::RefreshRegistration() {
    const unsigned installed = InstalledCameraCount();
    const DWORD protocol = InstalledProtocol();
    while (feeds_.size() < std::max(DefaultCameraCount, installed)) {
        const auto channel = static_cast<Channel>(feeds_.size());
        feeds_.push_back(std::make_unique<Feed>(channel));
        const auto name = L"Camera " + std::to_wstring(channel + 1);
        SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
    }
    if (setupProcess_ && WaitForSingleObject(setupProcess_, 0) == WAIT_OBJECT_0) {
        CloseHandle(setupProcess_);
        setupProcess_ = nullptr;
        if (requestedCamera_ < installed && protocol == CameraProtocol) SelectFeed(requestedCamera_);
        requestedCamera_ = MaxCameraCount;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (installed != installed_ || protocol != protocol_) InvalidateRect(hwnd_, nullptr, FALSE);
    installed_ = installed;
    protocol_ = protocol;
    if (SendMessageW(list_, LB_GETCURSEL, 0, 0) == LB_ERR) SelectFeed(0);
    ShowWindow(setup_, Ready() ? SW_HIDE : SW_SHOWNA);
    EnableWindow(setup_, !setupProcess_ && !closing_);
    SetCaption(setup_, installed_ ? L"Update virtual cameras" : L"Install virtual cameras");
    EnableWindow(add_, Ready() && installed_ < MaxCameraCount && !setupProcess_ && !closing_);
}

void App::LoadDevices() {
    std::vector<Device> found;
    enumeration_ = EnumerateDevices(found);
    if (SUCCEEDED(enumeration_)) devices_ = std::move(found);
    LoadSourceChoice();
    UpdateControls();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::LoadSourceChoice() {
    const auto& feed = Selected();
    auto input = combos_[0];
    SendMessageW(input, CB_RESETCONTENT, 0, 0);
    AddCombo(input, devices_.empty() ? L"No capture devices found" : L"Choose a camera or capture card");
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
        if (device.id == feed.input) selected = static_cast<int>(i + 1);
    }
    if (!feed.input.empty() && selected == 0) {
        AddCombo(input, L"Saved device is disconnected");
        selected = static_cast<int>(devices_.size() + 1);
    }
    SendMessageW(input, CB_SETCURSEL, selected, 0);
}

void App::SelectFeed(Channel channel) {
    if (channel >= feeds_.size()) return;
    if (channel != selected_) Selected().reader.Close();
    selected_ = channel;
    const auto& profile = Selected().profile;
    SendMessageW(list_, LB_SETCURSEL, channel, 0);
    LoadSourceChoice();
    SendMessageW(combos_[1], CB_SETCURSEL, std::ranges::find(Resolutions, profile.size) - std::begin(Resolutions), 0);
    SendMessageW(combos_[2], CB_SETCURSEL, std::ranges::find(FrameRates, profile.fps) - std::begin(FrameRates), 0);
    SendMessageW(combos_[3], CB_SETCURSEL, std::ranges::find(Formats, profile.format) - std::begin(Formats), 0);
    preview_.clear();
    UpdateControls();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::SaveChoice(int id) {
    auto& feed = Selected();
    if (feed.capture) return;
    const auto item = SendMessageW(combos_[id - SourceChoice], CB_GETCURSEL, 0, 0);
    if (item == CB_ERR) return;
    if (id == SourceChoice) {
        const auto index = SendMessageW(combos_[0], CB_GETITEMDATA, item, 0);
        feed.input = index > 0 && static_cast<size_t>(index) <= devices_.size() ? devices_[index - 1].id : L"";
        feed.error = SaveInput(selected_, feed.input);
    } else {
        const auto index = static_cast<size_t>(item);
        if (id == ResolutionChoice && index < std::size(Resolutions)) feed.profile.size = Resolutions[index];
        if (id == RateChoice && index < std::size(FrameRates)) feed.profile.fps = FrameRates[index];
        if (id == FormatChoice && index < std::size(Formats)) feed.profile.format = Formats[index];
        feed.error = SaveProfile(selected_, feed.profile);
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
    if (id >= SourceChoice && id <= FormatChoice && event == CBN_SELCHANGE) SaveChoice(id);
    if (event != BN_CLICKED) return;
    if (id == Refresh) LoadDevices();
    if (id == Setup && !Ready()) OpenSetup(std::max(DefaultCameraCount, installed_), false);
    if (id == AddCamera && Ready() && installed_ < MaxCameraCount) OpenSetup(installed_ + 1, true);
    if (id == RunFeed) {
        if (Selected().capture) StopFeed();
        else StartFeed();
        UpdateControls();
        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateRect(list_, nullptr, FALSE);
    }
}

void App::OpenSetup(unsigned count, bool adding) {
    if (setupProcess_) return;
    wchar_t executable[32768];
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length == ARRAYSIZE(executable)) return;
    const auto setup = std::filesystem::path(executable).parent_path() / L"FoniasCameraSetup.exe";
    const auto parameters = L"/count " + std::to_wstring(count);
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    launch.hwnd = hwnd_;
    launch.lpVerb = L"runas";
    launch.lpFile = setup.c_str();
    launch.lpParameters = parameters.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&launch)) {
        setupProcess_ = launch.hProcess;
        requestedCamera_ = adding ? count - 1 : MaxCameraCount;
        EnableWindow(setup_, FALSE);
        EnableWindow(add_, FALSE);
    } else if (GetLastError() != ERROR_CANCELLED) {
        MessageBoxW(hwnd_, L"Keep FoniasCameraSetup.exe next to the capture utility in the extracted folder.",
            L"Camera setup", MB_OK | MB_ICONINFORMATION);
    }
}

void App::StartFeed() {
    auto& feed = Selected();
    if (!std::ranges::any_of(devices_, [&](const Device& device) { return device.id == feed.input; })) return;
    feed.error = feed.route.Status();
    if (FAILED(feed.error)) return;
    const auto existing = std::ranges::find(sessions_, feed.input, &InputSession::input);
    if (existing != sessions_.end()) {
        const auto state = existing->capture->Status().state;
        if (state == CaptureState::Stopping || state == CaptureState::Idle) {
            feed.error = HRESULT_FROM_WIN32(ERROR_BUSY);
            return;
        }
        feed.capture = existing->capture;
    } else {
        auto capture = std::make_shared<Capture>();
        feed.error = capture->Start(feed.input, feed.profile);
        if (FAILED(feed.error)) return;
        sessions_.push_back({feed.input, capture});
        feed.capture = std::move(capture);
    }
    feed.route.SetSource(feed.capture->SourceKey());
}

void App::StopFeed() {
    auto& feed = Selected();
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
    if (closing_ && sessions_.empty()) {
        DestroyWindow(hwnd_);
        return;
    }
    auto& feed = Selected();
    if (!IsIconic(hwnd_) && Status(feed).state == CaptureState::Live && feed.reader.Read(frame_)) {
        MakePreview(frame_, PreviewSize, preview_);
    } else {
        preview_.clear();
    }
    UpdateControls();
    if (!sessions_.empty() && !IsIconic(hwnd_)) {
        InvalidateRect(hwnd_, &main_, FALSE);
        InvalidateRect(list_, nullptr, FALSE);
    }
}

void App::UpdateControls() {
    const auto& feed = Selected();
    const auto state = Status(feed).state;
    const bool active = state != CaptureState::Idle;
    for (auto combo : combos_) EnableWindow(combo, !active && !closing_);
    const bool connected = std::ranges::any_of(devices_, [&](const Device& device) { return device.id == feed.input; });
    EnableWindow(action_, !closing_ && (active ? state != CaptureState::Stopping : connected));
    SetCaption(action_, state == CaptureState::Stopping ? L"Stopping…" : active ? L"Stop feed" : L"Start feed");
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
    Rounded(dc, rect, S(9), enabled ? Field : Panel, GetFocus() == hwnd ? Lilac : Border);
    const auto index = SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
    if (index != CB_ERR) {
        DrawTextLine(dc, {rect.left + S(11), rect.top, rect.right - S(34), rect.bottom}, Body,
            ItemText(hwnd, static_cast<UINT>(index)), enabled ? Foreground : Muted);
    }
    const int x = rect.right - S(18), y = (rect.top + rect.bottom) / 2;
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, enabled ? Lilac : Muted);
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
    if (item.CtlType == ODT_LISTBOX) {
        Fill(item.hDC, rect, Panel);
        if (item.itemID >= feeds_.size()) return;
        InflateRect(&rect, -S(1), -S(2));
        Rounded(item.hDC, rect, S(9), selected ? RGB(49, 36, 67) : Panel, selected ? RGB(94, 66, 120) : Panel);
        const auto badge = StatusBadge(Status(*feeds_[item.itemID]).state);
        Dot(item.hDC, rect.left + S(13), (rect.top + rect.bottom - S(7)) / 2, S(7), badge.color);
        DrawTextLine(item.hDC, {rect.left + S(30), rect.top, rect.right - S(81), rect.bottom}, Strong,
            L"Camera " + std::to_wstring(item.itemID + 1), Foreground);
        DrawTextLine(item.hDC, {rect.left + S(107), rect.top, rect.right - S(11), rect.bottom}, Small,
            badge.label, badge.color, DT_RIGHT);
    } else if (item.CtlType == ODT_COMBOBOX) {
        Fill(item.hDC, rect, selected ? RGB(65, 47, 93) : Field);
        if (item.itemID == UINT_MAX) return;
        rect.left += S(10);
        DrawTextLine(item.hDC, rect, Body, ItemText(item.hwndItem, item.itemID), Foreground);
    } else {
        const bool primary = item.CtlID == Setup || (item.CtlID == RunFeed &&
            !feeds_.empty() && Status(Selected()).state == CaptureState::Idle);
        const bool onPanel = item.CtlID == AddCamera || item.CtlID == RunFeed;
        Fill(item.hDC, rect, onPanel ? Panel : Background);
        const COLORREF fill = enabled && primary ? (selected ? Lilac : Pink) : selected ? Border : Field;
        Rounded(item.hDC, rect, S(9), fill, enabled && primary ? fill : (focused ? Lilac : Border));
        wchar_t caption[120];
        GetWindowTextW(item.hwndItem, caption, ARRAYSIZE(caption));
        DrawTextLine(item.hDC, rect, Strong, caption, enabled ? (primary ? Background : Foreground) : Muted, DT_CENTER);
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
    TRIVERTEX vertices[] = {{0, 0, 8448, 4864, 11008, 0}, {client.right, S(96), 3840, 3072, 5888, 0}};
    GRADIENT_RECT gradient{0, 1};
    GradientFill(dc, vertices, ARRAYSIZE(vertices), &gradient, 1, GRADIENT_FILL_RECT_H);
    if (logo_) DrawIconEx(dc, S(24), S(20), logo_, S(68), S(68), 0, nullptr, DI_NORMAL);
    DrawTextLine(dc, {S(108), S(23), client.right - S(190), S(66)}, Title, L"Fonias Capture", Foreground);
    DrawTextLine(dc, {S(110), S(70), client.right - S(185), S(90)}, Body,
        L"Share your video with OBS and Google Meet", Muted);
    Rounded(dc, side_, S(17), Panel, Border);
    Rounded(dc, main_, S(17), Panel, Border);
    DrawTextLine(dc, {side_.left + S(17), side_.top + S(13), side_.right - S(12), side_.top + S(47)},
        Strong, L"Virtual cameras", Foreground);
    Fill(dc, {side_.left + S(15), side_.top + S(50), side_.right - S(15), side_.top + S(50) + 1}, Border);
    if (!feeds_.empty()) RenderFeed(dc);

    const int y = main_.bottom + S(18);
    const int footerRight = Ready() ? main_.right : main_.right - S(211);
    const auto setupState = Ready() ? std::to_wstring(installed_) + L" cameras installed" :
        installed_ ? L"Virtual cameras need an update" : L"Virtual cameras need setup";
    Dot(dc, side_.left + S(1), y + S(11), S(7), Ready() ? Live : Warning);
    DrawTextLine(dc, {side_.left + S(17), y, footerRight, y + S(27)}, Strong, setupState, Ready() ? Live : Warning);
    const auto hint = FAILED(enumeration_) ? L"Windows could not list your capture devices."
        : Ready() ? L"Keep Fonias open while sharing. Apps may select their own video quality."
                 : L"Approve Windows setup to make the cameras available in your apps.";
    DrawTextLine(dc, {side_.left + S(17), y + S(28), footerRight, y + S(50)}, Small, hint, Muted);
}

void App::RenderFeed(HDC dc) {
    const auto& feed = Selected();
    const auto status = Status(feed);
    const auto badge = StatusBadge(status.state);
    const int left = main_.left + S(21), right = main_.right - S(21), top = main_.top;
    const RECT chip{right - S(95), top + S(20), right, top + S(47)};
    DrawTextLine(dc, {left, top + S(14), chip.left - S(10), top + S(49)}, Heading, CameraNames[selected_], Foreground);
    Rounded(dc, chip, S(16), Field, Border);
    Dot(dc, chip.left + S(10), chip.top + S(10), S(7), badge.color);
    DrawTextLine(dc, {chip.left + S(23), chip.top, chip.right, chip.bottom}, Small, badge.label, badge.color);

    std::wstring detail = SizeText(feed.profile.size) + L"  ·  " + std::to_wstring(feed.profile.fps) +
        L" fps  ·  " + FormatNames[static_cast<unsigned>(feed.profile.format)];
    DrawTextLine(dc, {left, top + S(49), right, top + S(69)}, Small, detail, Muted);
    DrawPreview(dc, status);

    if (status.state == CaptureState::Live) {
        detail = L"Input  " + SizeText(status.size);
        if (status.fps) detail += L" at " + std::to_wstring(status.fps) + L" fps";
        if (std::ranges::count_if(feeds_, [&](const auto& other) { return other->capture == feed.capture; }) > 1) {
            detail += L"  ·  Shared input";
        }
    } else if (FAILED(status.error)) detail = ErrorText(status.error);
    else if (status.state == CaptureState::Idle) detail = L"Choose an input and start the feed.";
    else detail = L"Waiting for the capture device.";
    DrawTextLine(dc, {left, main_.bottom - S(44), right - S(155), main_.bottom - S(13)}, Small, detail,
        FAILED(status.error) ? Warning : Muted);
}

void App::DrawPreview(HDC dc, CaptureStatus status) {
    const RECT surface = previewRect_;
    Rounded(dc, surface, S(11), Background, Border);
    if (preview_.empty()) {
        const int x = (surface.left + surface.right) / 2, y = (surface.top + surface.bottom) / 2 - S(13);
        Rounded(dc, {x - S(20), y - S(15), x + S(20), y + S(15)}, S(9), RGB(34, 24, 50), RGB(103, 76, 137));
        Rounded(dc, {x - S(8), y - S(8), x + S(8), y + S(8)}, S(13), Background, Lilac);
        const auto hint = status.state == CaptureState::Idle ? L"Preview offline" : L"Waiting for video";
        DrawTextLine(dc, {surface.left, y + S(25), surface.right, y + S(53)}, Body, hint, Muted, DT_CENTER);
        return;
    }

    const int width = std::min<LONG>(surface.right - surface.left - 2, (surface.bottom - surface.top - 2) * 16 / 9);
    const int height = width * 9 / 16;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = PreviewSize.width;
    bitmap.bmiHeader.biHeight = -PreviewSize.height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, (surface.left + surface.right - width) / 2, (surface.top + surface.bottom - height) / 2,
        width, height, 0, 0, PreviewSize.width, PreviewSize.height, preview_.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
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
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        {
            App app(instance);
            if (app.Create(show)) result = app.Run();
        }
        MFShutdown();
    } else {
        MessageBoxW(nullptr, L"Windows Media Foundation could not start.", L"Fonias Capture Utility", MB_OK | MB_ICONERROR);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    CloseHandle(lock);
    return result;
}
