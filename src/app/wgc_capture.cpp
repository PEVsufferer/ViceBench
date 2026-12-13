// SPDX-License-Identifier: GPL-3.0-or-later
#include "wgc_capture.h"

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <mutex>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace vb {

struct WgcCapture::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice rt_dev{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frame_token{}, closed_token{};
    std::atomic<bool> closed{false};

    std::mutex mu;  // guards everything below and the immediate context
    std::vector<double> times;
    ComPtr<ID3D11Texture2D> latest;  // copy of the newest frame, content-sized
    int w = 0, h = 0;
    double latest_t = 0;
    winrt::Windows::Graphics::SizeInt32 pool_size{};

    void on_frame(const wgc::Direct3D11CaptureFramePool& sender) {
        auto frame = sender.TryGetNextFrame();
        if (!frame) return;
        const double t = static_cast<double>(frame.SystemRelativeTime().count()) * 1e-7;  // QPC-based, 100 ns units
        const auto cs = frame.ContentSize();
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> tex;
        access->GetInterface(IID_PPV_ARGS(&tex));
        std::lock_guard lk(mu);
        times.push_back(t);
        if (tex && cs.Width > 0 && cs.Height > 0) {
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d);
            const UINT cw = std::min<UINT>(cs.Width, d.Width), ch = std::min<UINT>(cs.Height, d.Height);
            if (!latest || w != static_cast<int>(cw) || h != static_cast<int>(ch)) {
                D3D11_TEXTURE2D_DESC n = d;
                n.Width = cw;
                n.Height = ch;
                n.MipLevels = 1;
                n.ArraySize = 1;
                n.Usage = D3D11_USAGE_DEFAULT;
                n.BindFlags = 0;
                n.CPUAccessFlags = 0;
                n.MiscFlags = 0;
                latest.Reset();
                if (FAILED(dev->CreateTexture2D(&n, nullptr, &latest))) return;
                w = static_cast<int>(cw);
                h = static_cast<int>(ch);
            }
            const D3D11_BOX box{0, 0, 0, cw, ch, 1};
            ctx->CopySubresourceRegion(latest.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
            latest_t = t;
        }
        if (cs.Width != pool_size.Width || cs.Height != pool_size.Height) {  // window resized
            pool_size = cs;
            sender.Recreate(rt_dev, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, cs);
        }
    }
};

WgcCapture::WgcCapture() = default;
WgcCapture::~WgcCapture() { stop(); }

bool WgcCapture::start(HWND hwnd, std::string& err) {
    stop();
    try {
        if (!wgc::GraphicsCaptureSession::IsSupported()) {
            err = "Windows.Graphics.Capture is not supported on this system";
            return false;
        }
        auto p = std::make_unique<Impl>();
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                     0, D3D11_SDK_VERSION, &p->dev, nullptr, &p->ctx))) {
            err = "D3D11CreateDevice failed";
            return false;
        }
        ComPtr<ID3D11Multithread> mt;
        if (SUCCEEDED(p->ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice> dxgi;
        p->dev.As(&dxgi);
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
        p->rt_dev = insp.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                      winrt::put_abi(p->item)));
        p->pool_size = p->item.Size();
        p->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            p->rt_dev, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, p->pool_size);
        Impl* raw = p.get();
        p->frame_token = p->pool.FrameArrived([raw](auto const& sender, auto const&) {
            try { raw->on_frame(sender); } catch (...) {}  // pool closing under us
        });
        p->closed_token = p->item.Closed([raw](auto const&, auto const&) { raw->closed = true; });
        p->session = p->pool.CreateCaptureSession(p->item);
        try { p->session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { p->session.IsBorderRequired(false); } catch (...) {}  // no yellow frame where Windows allows it
        // Windows rate-limits window capture by default (a third of the refresh rate here); ask for every frame.
        try { p->session.MinUpdateInterval(std::chrono::milliseconds(1)); } catch (...) {}
        p->session.StartCapture();
        p_ = std::move(p);
        return true;
    } catch (const winrt::hresult_error& e) {
        err = "window capture failed: " + winrt::to_string(e.message());
        return false;
    }
}

void WgcCapture::stop() {
    if (!p_) return;
    try {
        p_->pool.FrameArrived(p_->frame_token);
        p_->item.Closed(p_->closed_token);
        p_->session.Close();
        p_->pool.Close();
    } catch (...) {
    }
    { std::lock_guard lk(p_->mu); }  // let a callback that is already copying finish
    p_.reset();
}

bool WgcCapture::running() const { return p_ != nullptr; }
bool WgcCapture::closed() const { return p_ && p_->closed; }

std::vector<double> WgcCapture::take_frame_times() {
    std::vector<double> v;
    if (!p_) return v;
    std::lock_guard lk(p_->mu);
    v.swap(p_->times);
    return v;
}

bool WgcCapture::latest(CpuFrame& out) {
    if (!p_) return false;
    ComPtr<ID3D11Texture2D> staging;
    {
        // Only the GPU copy happens under the lock; waiting for it would make the frame callback miss frames.
        std::lock_guard lk(p_->mu);
        if (!p_->latest) return false;
        D3D11_TEXTURE2D_DESC d{};
        p_->latest->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(p_->dev->CreateTexture2D(&d, nullptr, &staging))) return false;
        p_->ctx->CopyResource(staging.Get(), p_->latest.Get());
        out.t = p_->latest_t;
    }
    D3D11_TEXTURE2D_DESC d{};
    staging->GetDesc(&d);
    D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr;
    for (int i = 0; (hr = p_->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)) ==
                        DXGI_ERROR_WAS_STILL_DRAWING && i < 500;
         ++i)
        Sleep(1);
    if (FAILED(hr)) return false;
    out.w = static_cast<int>(d.Width);
    out.h = static_cast<int>(d.Height);
    out.bgra.resize(static_cast<size_t>(out.w) * out.h * 4);
    for (int y = 0; y < out.h; ++y)
        memcpy(&out.bgra[static_cast<size_t>(y) * out.w * 4], static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
               static_cast<size_t>(out.w) * 4);
    p_->ctx->Unmap(staging.Get(), 0);
    return true;
}

bool save_png(const std::filesystem::path& file, const CpuFrame& f, std::string& err) {
    if (f.bgra.empty()) {
        err = "no frame to save";
        return false;
    }
    std::vector<uint8_t> px = f.bgra;
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;  // captured alpha is undefined; save opaque
    ComPtr<IWICImagingFactory> fac;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac));
    if (SUCCEEDED(hr)) hr = fac->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&fr, nullptr);
    if (SUCCEEDED(hr)) hr = fr->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = fr->SetSize(static_cast<UINT>(f.w), static_cast<UINT>(f.h));
    if (SUCCEEDED(hr)) hr = fr->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr) && fmt != GUID_WICPixelFormat32bppBGRA) hr = E_FAIL;
    if (SUCCEEDED(hr))
        hr = fr->WritePixels(static_cast<UINT>(f.h), static_cast<UINT>(f.w) * 4, static_cast<UINT>(px.size()), px.data());
    if (SUCCEEDED(hr)) hr = fr->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();
    if (FAILED(hr)) {
        char b[64];
        std::snprintf(b, sizeof b, "PNG encode failed (hr 0x%08lx)", static_cast<unsigned long>(hr));
        err = b;
        return false;
    }
    return true;
}

}  // namespace vb
