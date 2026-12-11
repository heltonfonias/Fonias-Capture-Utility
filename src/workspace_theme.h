#pragma once

#include <windows.h>
#include <array>

#include "workspace_resources.h"

namespace fonias::theme {

inline constexpr COLORREF Background = RGB(11, 11, 26);
inline constexpr COLORREF Sidebar = RGB(9, 11, 20);
inline constexpr COLORREF Panel = RGB(20, 24, 42);
inline constexpr COLORREF Border = RGB(41, 51, 76);
inline constexpr COLORREF Field = RGB(11, 11, 26);
inline constexpr COLORREF Preview = RGB(6, 8, 17);
inline constexpr COLORREF Foreground = RGB(245, 247, 255);
inline constexpr COLORREF Muted = RGB(167, 178, 203);
inline constexpr COLORREF Cyan = RGB(0, 229, 255);
inline constexpr COLORREF Blue = RGB(59, 130, 255);
inline constexpr COLORREF Purple = RGB(168, 85, 247);
inline constexpr COLORREF Live = RGB(50, 214, 161);
inline constexpr COLORREF Warning = RGB(255, 203, 102);
inline constexpr COLORREF Error = RGB(255, 99, 125);

class BrandAssets {
public:
    explicit BrandAssets(HINSTANCE instance);
    ~BrandAssets();
    BrandAssets(const BrandAssets&) = delete;
    BrandAssets& operator=(const BrandAssets&) = delete;

    bool Draw(HDC dc, int id, RECT bounds, BYTE opacity = 255) const;
    const wchar_t* FontFace(bool display, bool strong, bool chinese) const;

private:
    struct Artwork { HBITMAP bitmap{}; SIZE size{}; };
    std::array<Artwork, BRAND_FRAME - BRAND_LOGO + 1> images_{};
    std::array<HANDLE, BRAND_FONT_CHINESE - BRAND_FONT_REGULAR + 1> fonts_{};
};

void GradientButton(HDC dc, RECT bounds, int radius);

}
