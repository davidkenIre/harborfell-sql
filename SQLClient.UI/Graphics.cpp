#include "Graphics.h"

#include <algorithm>

#include "FileLog.h"

bool Graphics::Initialize(HWND hwnd) {
    hwnd_ = hwnd;
    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                                 reinterpret_cast<void**>(factory_.GetAddressOf()))))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
    return CreateDevice();
}

bool Graphics::EnsureDevice() { return dc_ ? true : CreateDevice(); }

bool Graphics::CreateDevice() {
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                                   &d3d_, nullptr, nullptr);
    if (FAILED(hr)) {
        // No usable GPU (RDP into some VMs, broken driver): WARP is a software rasteriser
        // and is plenty for a 2D app.
        FileLog::Write(L"Hardware Direct3D device unavailable (0x%08X); falling back to WARP", hr);
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &d3d_,
                               nullptr, nullptr);
    }
    if (FAILED(hr)) return false;

    ComPtr<IDXGIDevice> dxgiDevice;
    d3d_.As(&dxgiDevice);
    if (FAILED(factory_->CreateDevice(dxgiDevice.Get(), &d2dDevice_))) return false;
    if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) return false;

    ComPtr<IDXGIFactory2> dxgiFactory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgiFactory)))) return false;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    desc.Height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Scaling = DXGI_SCALING_STRETCH;
    if (FAILED(dxgiFactory->CreateSwapChainForComposition(d3d_.Get(), &desc, nullptr, &swapChain_))) return false;

    if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&dcomp_)))) return false;
    if (FAILED(dcomp_->CreateTargetForHwnd(hwnd_, TRUE, &dcompTarget_))) return false;
    if (FAILED(dcomp_->CreateVisual(&visual_))) return false;
    visual_->SetContent(swapChain_.Get());
    dcompTarget_->SetRoot(visual_.Get());
    dcomp_->Commit();

    ++generation_;
    return CreateTargetBitmap();
}

bool Graphics::CreateTargetBitmap() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                               D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                               dpi_, dpi_);
    if (FAILED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &target_))) return false;
    BindTarget();
    return true;
}

void Graphics::BindTarget() {
    if (!dc_) return;
    dc_->SetTarget(target_.Get());
    dc_->SetDpi(dpi_, dpi_);
}

void Graphics::DiscardDevice() {
    target_.Reset();
    visual_.Reset();
    dcompTarget_.Reset();
    dcomp_.Reset();
    swapChain_.Reset();
    dc_.Reset();
    d2dDevice_.Reset();
    d3d_.Reset();
}

void Graphics::Resize(UINT width, UINT height) {
    if (!swapChain_) return;
    dc_->SetTarget(nullptr);
    target_.Reset();
    if (FAILED(swapChain_->ResizeBuffers(0, std::max(1u, width), std::max(1u, height), DXGI_FORMAT_UNKNOWN, 0))) {
        DiscardDevice();
        return;
    }
    CreateTargetBitmap();
}

void Graphics::SetDpi(float dpi) {
    dpi_ = dpi;
    if (!swapChain_) return;
    dc_->SetTarget(nullptr);
    target_.Reset();
    CreateTargetBitmap();
}

void Graphics::Present() {
    if (!swapChain_) return;
    const HRESULT hr = swapChain_->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        FileLog::Write(L"Graphics device lost (0x%08X); recreating", hr);
        DiscardDevice();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}
