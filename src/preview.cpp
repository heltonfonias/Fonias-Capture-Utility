#include "preview.h"

#include "PreviewVertex.h"
#include "PreviewPixel.h"

#include <algorithm>

namespace fonias {

HRESULT PreviewRenderer::Initialize(HWND window) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(hr)) return hr;
    Ptr<IDXGIDevice1> dxgi;
    Ptr<IDXGIAdapter> adapter;
    Ptr<IDXGIFactory2> factory;
    if (FAILED(hr = device_.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter)) ||
        FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&factory))) ||
        FAILED(hr = dxgi->SetMaximumFrameLatency(1))) return hr;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    Ptr<IDXGIFactory5> modern;
    BOOL supported{};
    if (SUCCEEDED(factory.As(&modern)) &&
        SUCCEEDED(modern->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &supported, sizeof(supported))) &&
        supported) desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    hr = factory->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &chain_);
    if (FAILED(hr) && desc.Flags) {
        desc.Flags = 0;
        hr = factory->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &chain_);
    }
    if (FAILED(hr)) return hr;
    flags_ = desc.Flags;
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    D3D11_SAMPLER_DESC sampling{};
    sampling.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampling.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (FAILED(hr = device_->CreateVertexShader(PreviewVertex, sizeof(PreviewVertex), nullptr, &vertex_)) ||
        FAILED(hr = device_->CreatePixelShader(PreviewPixel, sizeof(PreviewPixel), nullptr, &pixel_)) ||
        FAILED(hr = device_->CreateSamplerState(&sampling, &sampler_))) return hr;
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_.Get(), nullptr, 0);
    context_->PSSetShader(pixel_.Get(), nullptr, 0);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    return S_OK;
}

HRESULT PreviewRenderer::Resize(Size size) {
    HRESULT hr{};
    if (target_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        target_.Reset();
        hr = chain_->ResizeBuffers(0, size.width, size.height, DXGI_FORMAT_UNKNOWN, flags_);
        if (FAILED(hr)) return hr;
    }
    Ptr<ID3D11Texture2D> buffer;
    if (FAILED(hr = chain_->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
        FAILED(hr = device_->CreateRenderTargetView(buffer.Get(), nullptr, &target_))) return hr;
    output_ = size;
    return S_OK;
}

HRESULT PreviewRenderer::PrepareInput(Size size) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (unsigned plane = 0; plane < 2; ++plane) {
        desc.Width = size.width >> plane;
        desc.Height = size.height >> plane;
        desc.Format = plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        auto hr = device_->CreateTexture2D(&desc, nullptr, planes_[plane].ReleaseAndGetAddressOf());
        if (FAILED(hr)) return hr;
        hr = device_->CreateShaderResourceView(planes_[plane].Get(), nullptr, views_[plane].ReleaseAndGetAddressOf());
        if (FAILED(hr)) return hr;
    }
    input_ = size;
    return S_OK;
}

HRESULT PreviewRenderer::Present(HWND window, const Frame& frame, bool gameMode) {
    RECT bounds{};
    if (!GetClientRect(window, &bounds) || !bounds.right || !bounds.bottom) return S_FALSE;
    const Size size{bounds.right, bounds.bottom};
    HRESULT hr{};
    if (!device_ && FAILED(hr = Initialize(window))) return hr;
    if (output_ != size && FAILED(hr = Resize(size))) return hr;
    if (input_ != frame.size && FAILED(hr = PrepareInput(frame.size))) return hr;

    const auto pixels = frame.pixels.data();
    const auto [width, height] = input_;
    context_->UpdateSubresource(planes_[0].Get(), 0, nullptr, pixels, width, 0);
    context_->UpdateSubresource(planes_[1].Get(), 0, nullptr, pixels + width * height, width, 0);
    const float scale = std::min(float(size.width) / width, float(size.height) / height);
    const float w = width * scale, h = height * scale;
    const D3D11_VIEWPORT viewport{(size.width - w) / 2, (size.height - h) / 2, w, h, 0, 1};
    const float black[] = {0, 0, 0, 1};
    ID3D11ShaderResourceView* views[] = {views_[0].Get(), views_[1].Get()};
    context_->RSSetViewports(1, &viewport);
    context_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(target_.Get(), black);
    context_->PSSetShaderResources(0, 2, views);
    context_->Draw(3, 0);
    // Never let an old preview frame hold up capture or input handling.
    // Borderless fullscreen stays windowed in DXGI. Allow a mid-refresh flip only by opt-in.
    const bool fast = gameMode && SupportsTearing();
    hr = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT | (fast ? DXGI_PRESENT_ALLOW_TEARING : 0));
    if (fast && hr == DXGI_ERROR_INVALID_CALL) {
        tearingRejected_ = true;
        hr = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    }
    return hr == DXGI_ERROR_WAS_STILL_DRAWING ? S_FALSE : hr;
}

void PreviewRenderer::Reset() {
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    *this = PreviewRenderer{};
}

}
