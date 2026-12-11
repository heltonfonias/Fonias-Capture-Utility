#include "workspace_theme.h"

#include <algorithm>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace fonias::theme {
namespace {

struct Bytes {
    BYTE* data{};
    DWORD size{};
};

Bytes Resource(HINSTANCE instance, int id) {
    const auto resource = FindResourceW(instance, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) return {};
    const auto handle = LoadResource(instance, resource);
    return {handle ? static_cast<BYTE*>(LockResource(handle)) : nullptr, SizeofResource(instance, resource)};
}

HBITMAP Decode(IWICImagingFactory* factory, Bytes encoded, SIZE& size, UINT targetWidth) {
    if (!encoded.data) return nullptr;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(encoded.data, encoded.size)) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame))) return nullptr;

    UINT width{}, height{};
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height || width > 4096 || height > 4096) return nullptr;
    ComPtr<IWICBitmapScaler> scaler;
    IWICBitmapSource* input = frame.Get();
    if (targetWidth < width && SUCCEEDED(factory->CreateBitmapScaler(&scaler))) {
        const auto targetHeight = std::max(1u, (height * targetWidth + width / 2) / width);
        if (SUCCEEDED(scaler->Initialize(frame.Get(), targetWidth, targetHeight, WICBitmapInterpolationModeFant))) {
            width = targetWidth;
            height = targetHeight;
            input = scaler.Get();
        }
    }
    ComPtr<IWICFormatConverter> pixels;
    if (FAILED(factory->CreateFormatConverter(&pixels)) ||
        FAILED(pixels->Initialize(input, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
            nullptr, 0.0, WICBitmapPaletteTypeCustom))) return nullptr;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(width);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(height);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    BYTE* data{};
    const auto image = CreateDIBSection(nullptr, &bitmap, DIB_RGB_COLORS, reinterpret_cast<void**>(&data), nullptr, 0);
    if (!image) return nullptr;
    if (FAILED(pixels->CopyPixels(nullptr, width * 4, width * height * 4, data))) {
        DeleteObject(image);
        return nullptr;
    }
    size = {static_cast<LONG>(width), static_cast<LONG>(height)};
    return image;
}

TRIVERTEX Vertex(LONG x, LONG y, COLORREF color) {
    return {x, y, static_cast<COLOR16>(GetRValue(color) << 8), static_cast<COLOR16>(GetGValue(color) << 8),
        static_cast<COLOR16>(GetBValue(color) << 8), 0};
}

}

BrandAssets::BrandAssets(HINSTANCE instance) {
    ComPtr<IWICImagingFactory> factory;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        const UINT dpi = GetDpiForSystem();
        for (int id = BRAND_LOGO; id <= BRAND_FRAME; ++id) {
            auto& image = images_[id - BRAND_LOGO];
            const int nominal = id == BRAND_LOGO ? 228 : id == BRAND_FRAME ? 256 : id == BRAND_CAMERA ? 46 : 24;
            image.bitmap = Decode(factory.Get(), Resource(instance, id), image.size,
                static_cast<UINT>(MulDiv(nominal, dpi, 96)));
        }
    }
    for (int id = BRAND_FONT_REGULAR; id <= BRAND_FONT_CHINESE; ++id) {
        const auto font = Resource(instance, id);
        DWORD count{};
        if (font.data) fonts_[id - BRAND_FONT_REGULAR] = AddFontMemResourceEx(font.data, font.size, nullptr, &count);
    }
}

BrandAssets::~BrandAssets() {
    for (const auto& image : images_) if (image.bitmap) DeleteObject(image.bitmap);
    for (auto font : fonts_) if (font) RemoveFontMemResourceEx(font);
}

const wchar_t* BrandAssets::FontFace(bool display, bool strong, bool chinese) const {
    if (chinese) return fonts_[3] ? L"Fonias Interface SC" : L"Microsoft YaHei UI";
    if (display && fonts_[2]) return L"Inter Display";
    if (strong && fonts_[1]) return L"Inter SemiBold";
    return fonts_[0] ? L"Inter" : L"Segoe UI";
}

bool BrandAssets::Draw(HDC dc, int id, RECT bounds, BYTE opacity) const {
    if (id < BRAND_LOGO || id > BRAND_FRAME) return false;
    const auto& image = images_[id - BRAND_LOGO];
    if (!image.bitmap) return false;
    const auto source = CreateCompatibleDC(dc);
    if (!source) return false;
    const auto prior = SelectObject(source, image.bitmap);
    const double scale = std::min(double(bounds.right - bounds.left) / image.size.cx,
        double(bounds.bottom - bounds.top) / image.size.cy);
    const int width = static_cast<int>(image.size.cx * scale);
    const int height = static_cast<int>(image.size.cy * scale);
    const BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
    const bool drawn = width > 0 && height > 0 && AlphaBlend(dc, (bounds.left + bounds.right - width) / 2,
        (bounds.top + bounds.bottom - height) / 2, width, height, source, 0, 0, image.size.cx, image.size.cy, blend);
    SelectObject(source, prior);
    DeleteDC(source);
    return drawn;
}

void GradientButton(HDC dc, RECT bounds, int radius) {
    const int saved = SaveDC(dc);
    if (!saved) return;
    // Region clipping uses device coordinates, including the viewport offset when printing child controls.
    POINT corners[] = {{bounds.left, bounds.top}, {bounds.right, bounds.bottom}};
    if (LPtoDP(dc, corners, ARRAYSIZE(corners))) {
        const auto clip = CreateRoundRectRgn(corners[0].x, corners[0].y, corners[1].x, corners[1].y, radius, radius);
        if (clip) {
            ExtSelectClipRgn(dc, clip, RGN_AND);
            DeleteObject(clip);
        }
    }
    TRIVERTEX vertices[] = {Vertex(bounds.left, bounds.top, Cyan), Vertex(bounds.right, bounds.top, Blue),
        Vertex(bounds.left, bounds.bottom, Blue), Vertex(bounds.right, bounds.bottom, Purple)};
    GRADIENT_TRIANGLE triangles[] = {{0, 1, 2}, {1, 2, 3}};
    GradientFill(dc, vertices, ARRAYSIZE(vertices), triangles, ARRAYSIZE(triangles), GRADIENT_FILL_TRIANGLE);
    RestoreDC(dc, saved);
}

}
