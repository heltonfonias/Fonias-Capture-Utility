#pragma once

#include "video.h"

#include <d3d11.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

namespace fonias {

class PreviewRenderer {
public:
    HRESULT Present(HWND window, const Frame& frame);
    void Reset();

private:
    template<typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    HRESULT Initialize(HWND window);
    HRESULT Resize(Size size);
    HRESULT PrepareInput(Size size);

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11DeviceContext> context_;
    Ptr<IDXGISwapChain1> chain_;
    Ptr<ID3D11RenderTargetView> target_;
    Ptr<ID3D11VertexShader> vertex_;
    Ptr<ID3D11PixelShader> pixel_;
    Ptr<ID3D11SamplerState> sampler_;
    Ptr<ID3D11Texture2D> planes_[2];
    Ptr<ID3D11ShaderResourceView> views_[2];
    Size input_{}, output_{};
};

}
