#include "capture.h"

#include <commctrl.h>
#include <mfapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>

using namespace fonias;

namespace {

constexpr wchar_t WindowClass[] = L"FoniasCaptureUtility.Window";
constexpr wchar_t SettingsKey[] = L"Software\\Fonias Capture Utility";
constexpr COLORREF Background = RGB(15, 19, 27);
constexpr COLORREF Panel = RGB(24, 31, 43);
constexpr COLORREF Border = RGB(47, 59, 77);
constexpr COLORREF Inset = RGB(9, 13, 20);
constexpr COLORREF Foreground = RGB(239, 244, 251);
constexpr COLORREF Muted = RGB(161, 176, 197);
constexpr COLORREF Accent = RGB(118, 222, 215);
constexpr COLORREF Warning = RGB(255, 190, 111);
constexpr Size PreviewSize{384, 216};
constexpr int RefreshId = 100;
constexpr int SetupId = 101;
constexpr int InputId = 110;
constexpr int ActionId = 120;

struct Feed {
    Feed(Channel channel, const wchar_t* name, const wchar_t* setting)
        : capture(channel), reader(channel), name(name), setting(setting) {}

    Capture capture;
    VideoReader reader;
    const wchar_t* name;
    const wchar_t* setting;
    std::wstring selected;
    HWND input{};
    HWND action{};
    HWND label{};
    Frame frame;
    std::vector<DWORD> preview;
    CaptureStatus status{CaptureState::Idle, S_OK, {}, 0};
    HRESULT actionError{S_OK};
};

void Fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void Rounded(HDC dc, RECT rect, int radius, COLORREF fill, COLORREF border) {
    const auto oldPen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, border);
    SetDCBrushColor(dc, fill);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}

void Label(HDC dc, RECT rect, HFONT font, const std::wstring& text, COLORREF color, UINT align = DT_LEFT) {
    const auto oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect,
        align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
}

std::wstring ReadSetting(const wchar_t* name) {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

void SaveSetting(const Feed& feed) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    const auto bytes = static_cast<DWORD>((feed.selected.size() + 1) * sizeof(wchar_t));
    RegSetValueExW(key, feed.setting, 0, REG_SZ, reinterpret_cast<const BYTE*>(feed.selected.c_str()), bytes);
    RegCloseKey(key);
}

bool DeviceInstalled(const GUID& camera) {
    wchar_t guid[40];
    StringFromGUID2(camera, guid, ARRAYSIZE(guid));
    const std::wstring classes = L"SOFTWARE\\Classes\\CLSID\\";
    const auto server = classes + guid + L"\\InprocServer32";
    const auto filter = classes + L"{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\" + guid;
    wchar_t module[MAX_PATH];
    DWORD bytes = sizeof(module);
    return RegGetValueW(HKEY_LOCAL_MACHINE, server.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, module, &bytes) == ERROR_SUCCESS &&
        GetFileAttributesW(module) != INVALID_FILE_ATTRIBUTES &&
        RegGetValueW(HKEY_LOCAL_MACHINE, filter.c_str(), L"FilterData", RRF_RT_REG_BINARY, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

std::wstring ErrorText(HRESULT result) {
    if (result == E_ACCESSDENIED) return L"Access denied. Check Windows camera privacy settings.";
    if (result == HRESULT_FROM_WIN32(ERROR_TIMEOUT)) return L"No frames received. Retrying…";
    wchar_t code[16];
    swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(result));
    return std::wstring(L"Could not open or read device (") + code + L").";
}

class App {
public:
    explicit App(HINSTANCE instance) : instance_(instance) {}

    ~App() {
        for (auto font : fonts_) if (font) DeleteObject(font);
    }

    bool Create(int show) {
        WNDCLASSEXW window{};
        window.cbSize = sizeof(window);
        window.lpfnWndProc = WindowProc;
        window.hInstance = instance_;
        window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        window.lpszClassName = WindowClass;
        if (!RegisterClassExW(&window)) return false;

        dpi_ = GetDpiForSystem();
        constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        RECT rect{0, 0, Scale(934), Scale(636)};
        AdjustWindowRectExForDpi(&rect, style, FALSE, 0, dpi_);
        hwnd_ = CreateWindowExW(0, WindowClass, L"Fonias Capture Utility", style, CW_USEDEFAULT, CW_USEDEFAULT,
            rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance_, this);
        if (!hwnd_) return false;
        ShowWindow(hwnd_, show);
        UpdateWindow(hwnd_);
        return true;
    }

    int Run() {
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (IsDialogMessageW(hwnd_, &message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return static_cast<int>(message.wParam);
    }

private:
    enum Font { Title, Heading, Text, Small };

    int Scale(int units) const { return MulDiv(units, dpi_, 96); }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            app->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        return app ? app->Handle(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
    }

    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            CreateControls();
            LoadDevices();
            Tick();
            SetTimer(hwnd_, 1, 120, nullptr);
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wparam);
            MakeFonts();
            const auto* rect = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize = {Scale(830), Scale(620)};
            return 0;
        }
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED && refresh_) Layout();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLORSTATIC: {
            auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, Muted);
            SetBkColor(dc, Panel);
            SetDCBrushColor(dc, Panel);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_PAINT:
            Paint();
            return 0;
        case WM_DRAWITEM:
            DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
            return TRUE;
        case WM_COMMAND:
            Command(LOWORD(wparam), HIWORD(wparam));
            return 0;
        case WM_TIMER:
            Tick();
            return 0;
        case WM_CLOSE:
            closing_ = true;
            for (auto& feed : feeds_) feed.capture.Stop();
            Tick();
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, 1);
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }

    HWND Control(const wchar_t* type, const wchar_t* caption, DWORD style, int id) {
        return CreateWindowExW(0, type, caption, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    }

    void CreateControls() {
        refresh_ = Control(WC_BUTTONW, L"Refresh inputs", BS_OWNERDRAW | WS_TABSTOP, RefreshId);
        setup_ = Control(WC_BUTTONW, L"Install virtual cameras", BS_OWNERDRAW | WS_TABSTOP, SetupId);
        for (unsigned i = 0; i < ChannelCount; ++i) {
            auto& feed = feeds_[i];
            feed.label = Control(WC_STATICW, i == 0 ? L"&Camera input" : L"Second &PC input", SS_LEFT, 0);
            feed.input = Control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, InputId + i);
            feed.action = Control(WC_BUTTONW, L"Start feed", BS_OWNERDRAW | WS_TABSTOP, ActionId + i);
            feed.selected = ReadSetting(feed.setting);
        }
        MakeFonts();
    }

    void MakeFonts() {
        for (auto font : fonts_) if (font) DeleteObject(font);
        const int sizes[] = {37, 24, 15, 14};
        const int weights[] = {FW_BOLD, FW_SEMIBOLD, FW_NORMAL, FW_NORMAL};
        for (unsigned i = 0; i < fonts_.size(); ++i) {
            fonts_[i] = CreateFontW(-Scale(sizes[i]), 0, 0, 0, weights[i], FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        }
        for (auto& feed : feeds_) {
            SendMessageW(feed.input, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Text]), TRUE);
            SendMessageW(feed.label, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_[Small]), TRUE);
            SendMessageW(feed.input, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), Scale(28));
            SendMessageW(feed.input, CB_SETITEMHEIGHT, 0, Scale(26));
        }
    }

    void Layout() {
        RECT client{};
        GetClientRect(hwnd_, &client);
        const int margin = Scale(32);
        const int gap = Scale(18);
        const int width = (client.right - 2 * margin - gap) / 2;
        const int top = Scale(132);
        const int bottom = client.bottom - Scale(100);
        MoveWindow(refresh_, client.right - margin - Scale(136), Scale(47), Scale(136), Scale(35), TRUE);
        MoveWindow(setup_, client.right - margin - Scale(180), bottom + Scale(27), Scale(180), Scale(38), TRUE);

        for (unsigned i = 0; i < ChannelCount; ++i) {
            const int left = margin + i * (width + gap);
            cards_[i] = {left, top, left + width, bottom};
            const int inset = Scale(19);
            previews_[i] = {left + inset, top + Scale(78), left + width - inset, bottom - Scale(138)};
            auto& feed = feeds_[i];
            MoveWindow(feed.label, left + inset, bottom - Scale(119), width - 2 * inset, Scale(20), TRUE);
            MoveWindow(feed.input, left + inset, bottom - Scale(94), width - 2 * inset, Scale(175), TRUE);
            MoveWindow(feed.action, left + inset, bottom - Scale(48), width - 2 * inset, Scale(32), TRUE);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void LoadDevices() {
        std::vector<Device> found;
        enumeration_ = EnumerateDevices(found);
        if (FAILED(enumeration_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        devices_ = std::move(found);
        for (auto& feed : feeds_) {
            SendMessageW(feed.input, CB_RESETCONTENT, 0, 0);
            const auto first = devices_.empty() ? L"No capture devices found" : L"Select a capture device";
            SendMessageW(feed.input, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(first));
            int selected = 0;
            for (size_t i = 0; i < devices_.size(); ++i) {
                const auto& device = devices_[i];
                std::wstring name = device.name;
                const auto duplicates = std::count_if(devices_.begin(), devices_.end(), [&](const Device& other) {
                    return other.name == device.name;
                });
                if (duplicates > 1) {
                    const auto earlier = std::count_if(devices_.begin(), devices_.begin() + i, [&](const Device& other) {
                        return other.name == device.name;
                    });
                    name += L" (" + std::to_wstring(earlier + 1) + L")";
                }
                const auto item = SendMessageW(feed.input, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
                if (item >= 0) {
                    SendMessageW(feed.input, CB_SETITEMDATA, item, i + 1);
                    if (feed.selected == device.id) selected = static_cast<int>(item);
                }
            }
            if (!feed.selected.empty() && selected == 0) {
                const auto missing = SendMessageW(feed.input, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Saved device is disconnected"));
                if (missing >= 0) selected = static_cast<int>(missing);
            }
            SendMessageW(feed.input, CB_SETCURSEL, selected, 0);
        }
        Tick();
    }

    void Command(int id, int event) {
        if (closing_) return;
        if (id == RefreshId && event == BN_CLICKED) LoadDevices();
        if (id == SetupId && event == BN_CLICKED) OpenSetup();
        for (unsigned i = 0; i < ChannelCount; ++i) {
            auto& feed = feeds_[i];
            if (id == InputId + static_cast<int>(i) && event == CBN_SELCHANGE && !feed.capture.Active()) {
                const auto item = SendMessageW(feed.input, CB_GETCURSEL, 0, 0);
                const auto index = SendMessageW(feed.input, CB_GETITEMDATA, item, 0);
                feed.selected = index > 0 && static_cast<size_t>(index) <= devices_.size() ? devices_[index - 1].id : L"";
                feed.actionError = S_OK;
                SaveSetting(feed);
                Tick();
                InvalidateRect(hwnd_, &cards_[i], FALSE);
            }
            if (id != ActionId + static_cast<int>(i) || event != BN_CLICKED) continue;
            if (feed.capture.Active()) {
                feed.capture.Stop();
            } else if (std::ranges::any_of(devices_, [&](const Device& device) { return device.id == feed.selected; })) {
                const auto& other = feeds_[1 - i];
                feed.actionError = other.capture.Active() && other.selected == feed.selected
                    ? HRESULT_FROM_WIN32(ERROR_BUSY) : feed.capture.Start(feed.selected);
            }
            Tick();
        }
    }

    void OpenSetup() {
        if (installed_) return;
        wchar_t executable[32768];
        const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
        if (!length || length == ARRAYSIZE(executable)) return;
        const auto setup = std::filesystem::path(executable).parent_path() / L"FoniasCameraSetup.exe";
        SHELLEXECUTEINFOW launch{};
        launch.cbSize = sizeof(launch);
        launch.fMask = SEE_MASK_FLAG_NO_UI;
        launch.hwnd = hwnd_;
        launch.lpVerb = L"runas";
        launch.lpFile = setup.c_str();
        launch.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&launch) && GetLastError() != ERROR_CANCELLED) {
            MessageBoxW(hwnd_, L"Open Fonias Capture Utility from the folder containing FoniasCameraSetup.exe.",
                L"Camera setup", MB_OK | MB_ICONINFORMATION);
        }
    }

    void Tick() {
        bool redraw = false;
        if (GetTickCount64() - lastCheck_ >= 1000 || lastCheck_ == 0) {
            lastCheck_ = GetTickCount64();
            const bool installed = DeviceInstalled(CameraId) && DeviceInstalled(SecondPcId);
            redraw = installed != installed_;
            installed_ = installed;
            ShowWindow(setup_, installed_ ? SW_HIDE : SW_SHOWNA);
        }
        bool active = false;
        for (auto& feed : feeds_) {
            const auto previous = feed.status.state;
            feed.status = feed.capture.Status();
            const bool running = feed.status.state != CaptureState::Idle;
            active |= running;
            redraw |= previous != feed.status.state || running || FAILED(feed.actionError);
            const bool connected = std::ranges::any_of(devices_, [&](const Device& device) { return device.id == feed.selected; });
            EnableWindow(feed.input, !running && !closing_);
            EnableWindow(feed.action, !closing_ && (running ? feed.status.state != CaptureState::Stopping : connected));
            if (previous != feed.status.state) {
                SetWindowTextW(feed.action, feed.status.state == CaptureState::Stopping ? L"Stopping…" :
                    (running ? L"Stop feed" : L"Start feed"));
            }
            if (!IsIconic(hwnd_) && feed.status.state == CaptureState::Live && feed.reader.Read(feed.frame)) {
                MakePreview(feed.frame, PreviewSize, feed.preview);
            } else {
                feed.preview.clear();
                if (!running) feed.reader.Close();
            }
        }
        if (closing_ && !active) DestroyWindow(hwnd_);
        else if (redraw) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void Paint() {
        PAINTSTRUCT paint{};
        const HDC target = BeginPaint(hwnd_, &paint);
        RECT client{};
        GetClientRect(hwnd_, &client);
        const HDC buffer = CreateCompatibleDC(target);
        const HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
        if (buffer && bitmap) {
            const auto oldBitmap = SelectObject(buffer, bitmap);
            Render(buffer, client);
            BitBlt(target, paint.rcPaint.left, paint.rcPaint.top, paint.rcPaint.right - paint.rcPaint.left,
                paint.rcPaint.bottom - paint.rcPaint.top, buffer, paint.rcPaint.left, paint.rcPaint.top, SRCCOPY);
            SelectObject(buffer, oldBitmap);
        } else {
            Render(target, client);
        }
        if (buffer) DeleteDC(buffer);
        if (bitmap) DeleteObject(bitmap);
        EndPaint(hwnd_, &paint);
    }

    void Render(HDC dc, RECT client) {
        Fill(dc, client, Background);
        Label(dc, {Scale(33), Scale(19), client.right - Scale(200), Scale(37)}, fonts_[Small], L"F O N I A S", Accent);
        Label(dc, {Scale(30), Scale(37), client.right - Scale(186), Scale(86)}, fonts_[Title], L"Capture Utility", Foreground);
        Label(dc, {Scale(33), Scale(87), client.right - Scale(32), Scale(110)}, fonts_[Text],
            L"Share your camera and second PC with OBS and another app.", Muted);
        for (unsigned i = 0; i < ChannelCount; ++i) DrawFeed(dc, i);

        const int footer = cards_[0].bottom + Scale(18);
        Fill(dc, {Scale(32), footer, client.right - Scale(32), footer + 1}, Border);
        const int textRight = client.right - Scale(installed_ ? 32 : 228);
        const std::wstring setupState = installed_ ? L"Virtual cameras installed" : L"Virtual cameras need one-time setup";
        Label(dc, {Scale(32), footer + Scale(12), textRight, footer + Scale(34)}, fonts_[Text], setupState, installed_ ? Accent : Warning);
        const std::wstring instruction = FAILED(enumeration_) ? ErrorText(enumeration_) : installed_
            ? L"In both apps, select the matching Fonias camera. Keep this utility open while sharing."
            : L"Install once, then select the Fonias outputs in both apps.";
        Label(dc, {Scale(32), footer + Scale(36), textRight, footer + Scale(57)}, fonts_[Small], instruction, Muted);
    }

    void DrawFeed(HDC dc, unsigned index) {
        const auto& feed = feeds_[index];
        const RECT card = cards_[index];
        const RECT surface = previews_[index];
        Rounded(dc, card, Scale(15), Panel, Border);
        const int left = card.left + Scale(19);
        const int right = card.right - Scale(19);
        Label(dc, {left, card.top + Scale(14), right, card.top + Scale(44)}, fonts_[Heading], feed.name, Foreground);
        std::wstring status = L"Idle";
        COLORREF color = Muted;
        switch (feed.status.state) {
        case CaptureState::Opening: status = L"Opening capture device…"; color = Warning; break;
        case CaptureState::Stopping: status = L"Closing capture device…"; color = Warning; break;
        case CaptureState::Waiting: status = ErrorText(feed.status.error); color = Warning; break;
        case CaptureState::Live:
            status = L"Live  ·  " + std::to_wstring(feed.status.size.width) + L" × " + std::to_wstring(feed.status.size.height);
            if (feed.status.fps) status += L"  ·  " + std::to_wstring(feed.status.fps) + L" fps";
            color = Accent;
            break;
        case CaptureState::Idle:
            if (FAILED(feed.actionError) || FAILED(feed.status.error)) {
                const HRESULT error = FAILED(feed.actionError) ? feed.actionError : feed.status.error;
                status = error == HRESULT_FROM_WIN32(ERROR_BUSY) ? L"This device is in use by the other feed." : ErrorText(error);
                color = Warning;
            }
            break;
        }
        Label(dc, {left, card.top + Scale(47), right, card.top + Scale(68)}, fonts_[Small], status, color);
        Fill(dc, surface, Inset);
        if (feed.preview.empty()) {
            std::wstring empty = feed.status.state == CaptureState::Idle ? L"Start the feed to preview your input" : L"Waiting for video";
            Label(dc, surface, fonts_[Small], empty, Muted, DT_CENTER);
            return;
        }
        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = PreviewSize.width;
        bitmap.bmiHeader.biHeight = -PreviewSize.height;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        const int width = std::min(surface.right - surface.left, (surface.bottom - surface.top) * 16 / 9);
        const int height = width * 9 / 16;
        StretchDIBits(dc, (surface.left + surface.right - width) / 2, (surface.top + surface.bottom - height) / 2,
            width, height, 0, 0, PreviewSize.width, PreviewSize.height, feed.preview.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
    }

    void DrawButton(const DRAWITEMSTRUCT& button) {
        const bool enabled = !(button.itemState & ODS_DISABLED);
        const bool pressed = (button.itemState & ODS_SELECTED) != 0;
        const bool primary = button.CtlID == SetupId || (button.CtlID >= ActionId &&
            button.CtlID < ActionId + ChannelCount && !feeds_[button.CtlID - ActionId].capture.Active());
        Fill(button.hDC, button.rcItem, button.CtlID >= ActionId ? Panel : Background);
        const COLORREF fill = enabled && primary ? (pressed ? RGB(90, 190, 185) : Accent) : (pressed ? Border : Panel);
        Rounded(button.hDC, button.rcItem, Scale(8), fill, enabled && primary ? fill : Border);
        wchar_t caption[100];
        GetWindowTextW(button.hwndItem, caption, ARRAYSIZE(caption));
        Label(button.hDC, button.rcItem, fonts_[Text], caption, !enabled ? Muted : (primary ? Background : Foreground), DT_CENTER);
        if (button.itemState & ODS_FOCUS) {
            auto focus = button.rcItem;
            InflateRect(&focus, -Scale(4), -Scale(4));
            DrawFocusRect(button.hDC, &focus);
        }
    }

    HINSTANCE instance_;
    HWND hwnd_{};
    HWND refresh_{};
    HWND setup_{};
    UINT dpi_{96};
    std::array<HFONT, 4> fonts_{};
    std::array<RECT, ChannelCount> cards_{}, previews_{};
    Feed feeds_[ChannelCount] = {{Channel::Camera, CameraName, L"CameraInput"}, {Channel::SecondPc, SecondPcName, L"SecondPcInput"}};
    std::vector<Device> devices_;
    HRESULT enumeration_{S_OK};
    ULONGLONG lastCheck_{};
    bool installed_{};
    bool closing_{};
};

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
