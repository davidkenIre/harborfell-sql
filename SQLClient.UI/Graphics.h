#pragma once

// Direct3D 11 -> DXGI swap chain -> DirectComposition -> the window.
//
// Why DirectComposition rather than the simpler ID2D1HwndRenderTarget: Mica. The backdrop
// only shows through where the window's content is transparent, and an HWND render target
// cannot present per-pixel alpha to DWM. A premultiplied-alpha swap chain composed onto the
// window with DirectComposition (and WS_EX_NOREDIRECTIONBITMAP, so there is no GDI surface
// underneath) is the documented way to get it - the same route Windows Terminal uses.

#include <d2d1_3.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

class Graphics {
public:
    bool Initialize(HWND hwnd);  // factories + device; false only if Direct2D itself is unavailable
    bool EnsureDevice();         // recreates the device after a loss; false if that failed
    void DiscardDevice();
    void Resize(UINT width, UINT height);
    void SetDpi(float dpi);
    void BindTarget();  // makes the swap chain's back buffer the context's target again
    void Present();

    ID2D1DeviceContext* Context() const { return dc_.Get(); }
    ID2D1Factory1* Factory() const { return factory_.Get(); }
    IDWriteFactory* DWrite() const { return dwrite_.Get(); }
    IWICImagingFactory* Wic() const { return wic_.Get(); }
    float Dpi() const { return dpi_; }
    unsigned Generation() const { return generation_; }  // bumps whenever device resources are recreated

private:
    bool CreateDevice();
    bool CreateTargetBitmap();

    HWND hwnd_ = nullptr;
    float dpi_ = 96;
    unsigned generation_ = 0;
    ComPtr<ID2D1Factory1> factory_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<ID3D11Device> d3d_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDCompositionDevice> dcomp_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual> visual_;
};
