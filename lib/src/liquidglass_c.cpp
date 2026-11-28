// Liquid Glass for Windows - C API and window host
// https://github.com/retro7/liquid-glass-windows - MIT License

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "liquidglass.h"
#include "liquidglass_c.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;

// The C structs are the C++ structs seen from C: same fields, same order.
static_assert(sizeof(lg_shape) == sizeof(lg::Shape), "lg_shape layout");
static_assert(offsetof(lg_shape, dispersion) == offsetof(lg::Shape, dispersion), "lg_shape layout");
static_assert(sizeof(lg_material) == sizeof(lg::Material), "lg_material layout");
static_assert(offsetof(lg_material, pointer) == offsetof(lg::Material, pointer), "lg_material layout");
static_assert(offsetof(lg_material, edge_darkening) == offsetof(lg::Material, edgeDarkening), "lg_material layout");
static_assert(offsetof(lg_material, light_tint) == offsetof(lg::Material, lightTint), "lg_material layout");
static_assert(sizeof(lg::Refraction) == sizeof(int32_t), "lg_material layout");
static_assert(sizeof(lg_rect) == sizeof(lg::Rect), "lg_rect layout");

namespace
{
thread_local std::string g_error;

int SetError(HRESULT hr, const std::string& what)
{
    char code[32];
    snprintf(code, sizeof code, " (hr=0x%08X)", (unsigned)hr);
    g_error = what.find("hr=0x") == std::string::npos ? what + code : what; // the C++ message may carry the code already
    return hr < 0 ? (int)hr : -1;
}

const lg::Shape* AsCpp(const lg_shape* s) { return reinterpret_cast<const lg::Shape*>(s); }
const lg::Material& AsCpp(const lg_material* m)
{
    static const lg::Material defaults{};
    return m ? *reinterpret_cast<const lg::Material*>(m) : defaults;
}

struct RT
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
};

HRESULT MakeRT(ID3D11Device* dev, RT& rt, int w, int h)
{
    rt = RT{};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS; // copyable to and from the swap chain
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev->CreateTexture2D(&td, nullptr, &rt.tex);
    if (FAILED(hr)) return hr;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(hr = dev->CreateRenderTargetView(rt.tex.Get(), &rd, &rt.rtv))) return hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    return dev->CreateShaderResourceView(rt.tex.Get(), &sd, &rt.srv);
}

HRESULT MakeImage(ID3D11Device* dev, const void* pixels, int w, int h, int stride, DXGI_FORMAT fmt,
                  ComPtr<ID3D11ShaderResourceView>& srv)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels, (UINT)stride, 0};
    ComPtr<ID3D11Texture2D> tex;
    HRESULT hr = dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr)) return hr;
    return dev->CreateShaderResourceView(tex.Get(), nullptr, &srv);
}
} // namespace

struct lg_renderer
{
    lg::Renderer r;
};

struct lg_host
{
    HWND hwnd = nullptr;
    uint32_t flags = 0;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> backRtv;
    RT scene, comp;
    int w = 0, h = 0;
    ComPtr<ID3D11ShaderResourceView> backdrop, overlay;
    int bw = 0, bh = 0;
    lg::Renderer glass;
    std::string adapter;

    HRESULT Resize(int nw, int nh)
    {
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        backRtv.Reset();
        back.Reset();
        scene = RT{};
        comp = RT{};
        ctx->Flush();
        HRESULT hr = swap->ResizeBuffers(0, (UINT)nw, (UINT)nh, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return hr;
        if (FAILED(hr = swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return hr;
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(hr = dev->CreateRenderTargetView(back.Get(), &rd, &backRtv))) return hr;
        if (FAILED(hr = MakeRT(dev.Get(), scene, nw, nh))) return hr;
        if (FAILED(hr = MakeRT(dev.Get(), comp, nw, nh))) return hr;
        w = nw;
        h = nh;
        return S_OK;
    }
};

extern "C" {

LG_API uint32_t lg_version(void) { return LG_VERSION; }
LG_API const char* lg_last_error(void) { return g_error.c_str(); }

LG_API void lg_shape_init(lg_shape* s)
{
    if (s) new (s) lg::Shape{}; // lg_shape and lg::Shape share their layout
}
LG_API void lg_material_init(lg_material* m)
{
    if (m) new (m) lg::Material{};
}
LG_API float lg_material_init_look(lg_material* m, int32_t look)
{
    const lg::Look l = look == LG_LOOK_IOS26 ? lg::Look::Ios26 : lg::Look::Ios27;
    if (m) new (m) lg::Material(lg::MaterialFor(l));
    return lg::FrostFor(l, 1.0f);
}

LG_API void lg_draw_params_init(lg_draw_params* p)
{
    if (!p) return;
    std::memset(p, 0, sizeof *p);
    p->scale = 1;
    p->opacity = 1;
    p->layer = LG_LAYER_BASE;
}

// ------------------------------------------------------------------ renderer

LG_API lg_renderer* lg_renderer_create(void* device)
{
    auto* r = new (std::nothrow) lg_renderer;
    if (!r)
    {
        SetError(E_OUTOFMEMORY, "lg_renderer_create");
        return nullptr;
    }
    HRESULT hr = r->r.Initialize(static_cast<ID3D11Device*>(device));
    if (FAILED(hr))
    {
        SetError(hr, r->r.LastError());
        delete r;
        return nullptr;
    }
    return r;
}

LG_API void lg_renderer_destroy(lg_renderer* r) { delete r; }

LG_API int lg_renderer_prepare_backdrop(lg_renderer* r, void* context, void* srv, int32_t width, int32_t height,
                                        float frost, float scale)
{
    if (!r) return SetError(E_INVALIDARG, "lg_renderer_prepare_backdrop: renderer is null");
    HRESULT hr = r->r.PrepareBackdrop(static_cast<ID3D11DeviceContext*>(context), static_cast<ID3D11ShaderResourceView*>(srv),
                                      width, height, frost, scale);
    return FAILED(hr) ? SetError(hr, r->r.LastError()) : 0;
}

LG_API int lg_renderer_draw(lg_renderer* r, void* context, const lg_draw_params* p, const lg_shape* shapes, int32_t count,
                            const lg_material* material, lg_rect* out_rects, int32_t max_rects)
{
    if (!r || !p) return SetError(E_INVALIDARG, "lg_renderer_draw: renderer or params is null");
    lg::DrawParams dp;
    dp.target = static_cast<ID3D11RenderTargetView*>(p->target_rtv);
    dp.width = p->width;
    dp.height = p->height;
    dp.scale = p->scale;
    dp.opacity = p->opacity;
    dp.layer = p->layer == LG_LAYER_LENS ? lg::Layer::Lens : lg::Layer::Base;
    dp.overlay = static_cast<ID3D11ShaderResourceView*>(p->overlay_srv);
    dp.backdrop = static_cast<ID3D11ShaderResourceView*>(p->backdrop_srv);
    dp.premultipliedSrgbOutput = p->premultiplied_srgb_output != 0;
    dp.plainTarget = static_cast<ID3D11RenderTargetView*>(p->plain_target_rtv);
    return r->r.Draw(static_cast<ID3D11DeviceContext*>(context), dp, AsCpp(shapes), count, AsCpp(material),
                     reinterpret_cast<lg::Rect*>(out_rects), max_rects);
}

// ------------------------------------------------------------------ host

LG_API lg_host* lg_host_create(void* hwnd, uint32_t flags)
{
    if (!hwnd || !IsWindow(static_cast<HWND>(hwnd)))
    {
        SetError(E_INVALIDARG, "lg_host_create: not a window handle");
        return nullptr;
    }
    auto* h = new (std::nothrow) lg_host;
    if (!h)
    {
        SetError(E_OUTOFMEMORY, "lg_host_create");
        return nullptr;
    }
    h->hwnd = static_cast<HWND>(hwnd);
    h->flags = flags;

    auto fail = [&](HRESULT hr, const char* what) -> lg_host*
    {
        SetError(hr, std::string("lg_host_create: ") + what);
        delete h;
        return nullptr;
    };

    ComPtr<IDXGIFactory2> fac;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&fac));
    if (FAILED(hr)) return fail(hr, "CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIFactory6> f6;
    if (SUCCEEDED(fac.As(&f6)))
        f6->EnumAdapterByGpuPreference(0, (flags & LG_HOST_INTEGRATED_GPU) ? DXGI_GPU_PREFERENCE_MINIMUM_POWER
                                                                          : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                       IID_PPV_ARGS(&adapter));
    D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_DRIVER_TYPE dt = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    hr = D3D11CreateDevice(adapter.Get(), dt, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 2, D3D11_SDK_VERSION, &h->dev,
                           nullptr, &h->ctx);
    if (hr == E_INVALIDARG)
        hr = D3D11CreateDevice(adapter.Get(), dt, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls + 1, 1, D3D11_SDK_VERSION,
                               &h->dev, nullptr, &h->ctx);
    if (FAILED(hr)) return fail(hr, "D3D11CreateDevice");

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> used;
    if (SUCCEEDED(h->dev.As(&dxgiDev)) && SUCCEEDED(dxgiDev->GetAdapter(&used)))
    {
        DXGI_ADAPTER_DESC d{};
        used->GetDesc(&d);
        int n = WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, nullptr, 0, nullptr, nullptr);
        h->adapter.resize(n > 0 ? n - 1 : 0);
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, &h->adapter[0], n, nullptr, nullptr);
        ComPtr<IDXGIFactory2> owner;
        if (SUCCEEDED(used->GetParent(IID_PPV_ARGS(&owner)))) fac = owner; // the swap chain must come from the device's factory
    }

    RECT rc{};
    GetClientRect(h->hwnd, &rc);
    int w = std::max<int>(1, rc.right - rc.left), hh = std::max<int>(1, rc.bottom - rc.top);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = (UINT)w;
    sd.Height = (UINT)hh;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_NONE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (FAILED(hr = fac->CreateSwapChainForHwnd(h->dev.Get(), h->hwnd, &sd, nullptr, nullptr, &h->swap)))
        return fail(hr, "CreateSwapChainForHwnd");
    fac->MakeWindowAssociation(h->hwnd, DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(hr = h->glass.Initialize(h->dev.Get()))) return fail(hr, h->glass.LastError());
    if (FAILED(hr = h->Resize(w, hh))) return fail(hr, "creating the frame buffers");
    return h;
}

LG_API void lg_host_destroy(lg_host* h)
{
    if (!h) return;
    if (h->ctx)
    {
        h->ctx->ClearState();
        h->ctx->Flush();
    }
    delete h;
}

LG_API const char* lg_host_adapter_name(lg_host* h) { return h ? h->adapter.c_str() : ""; }

LG_API int lg_host_set_backdrop_bgra(lg_host* h, const void* pixels, int32_t width, int32_t height, int32_t stride)
{
    if (!h) return SetError(E_INVALIDARG, "lg_host_set_backdrop_bgra: host is null");
    if (!pixels || width <= 0 || height <= 0 || stride < width * 4)
        return SetError(E_INVALIDARG, "lg_host_set_backdrop_bgra: bad image");
    ComPtr<ID3D11ShaderResourceView> srv;
    // sRGB: the pixels are ordinary display colours and the glass works in linear light
    HRESULT hr = MakeImage(h->dev.Get(), pixels, width, height, stride, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, srv);
    if (FAILED(hr)) return SetError(hr, "lg_host_set_backdrop_bgra: CreateTexture2D");
    h->backdrop = srv;
    h->bw = width;
    h->bh = height;
    return 0;
}

LG_API int lg_host_set_overlay_bgra(lg_host* h, const void* pixels, int32_t width, int32_t height, int32_t stride)
{
    if (!h) return SetError(E_INVALIDARG, "lg_host_set_overlay_bgra: host is null");
    if (!pixels)
    {
        h->overlay.Reset();
        return 0;
    }
    if (width <= 0 || height <= 0 || stride < width * 4) return SetError(E_INVALIDARG, "lg_host_set_overlay_bgra: bad image");
    ComPtr<ID3D11ShaderResourceView> srv;
    // not sRGB: the shader composites the overlay in display space, as Direct2D and GDI+ do
    HRESULT hr = MakeImage(h->dev.Get(), pixels, width, height, stride, DXGI_FORMAT_B8G8R8A8_UNORM, srv);
    if (FAILED(hr)) return SetError(hr, "lg_host_set_overlay_bgra: CreateTexture2D");
    h->overlay = srv;
    return 0;
}

LG_API int lg_host_render(lg_host* h, const lg_shape* shapes, int32_t shape_count, const lg_shape* lenses,
                          int32_t lens_count, const lg_material* material, float frost, float scale)
{
    if (!h) return SetError(E_INVALIDARG, "lg_host_render: host is null");
    RECT rc{};
    GetClientRect(h->hwnd, &rc);
    int w = rc.right - rc.left, hh = rc.bottom - rc.top;
    if (w <= 0 || hh <= 0) return 0; // minimised
    HRESULT hr;
    if ((w != h->w || hh != h->h) && FAILED(hr = h->Resize(w, hh))) return SetError(hr, "lg_host_render: resize");
    if (scale <= 0) scale = 1;

    auto* c = h->ctx.Get();
    if (h->backdrop)
    {
        // scale the image to cover the window, cropping the longer side
        float av = (float)w / hh, ai = (float)h->bw / h->bh, sx = 1, sy = 1;
        if (av > ai) sy = ai / av;
        else sx = av / ai;
        const float so[4] = {sx, sy, 0.5f - 0.5f * sx, 0.5f - 0.5f * sy};
        h->glass.Blit(c, h->backdrop.Get(), h->scene.rtv.Get(), w, hh, so);
    }
    else
    {
        const float grey[4] = {0.02f, 0.02f, 0.025f, 1};
        c->ClearRenderTargetView(h->scene.rtv.Get(), grey);
    }
    if (FAILED(hr = h->glass.PrepareBackdrop(c, h->scene.srv.Get(), w, hh, frost, scale)))
        return SetError(hr, h->glass.LastError());
    c->CopyResource(h->back.Get(), h->scene.tex.Get());
    const bool lens = lenses && lens_count > 0;
    if (lens) c->CopyResource(h->comp.tex.Get(), h->scene.tex.Get());

    const lg::Material& mat = AsCpp(material);
    lg::DrawParams dp;
    dp.target = h->backRtv.Get();
    dp.width = w;
    dp.height = hh;
    dp.scale = scale;
    dp.overlay = h->overlay.Get();
    // while a lens is up, the same pass also writes the glass without its labels: that is what the
    // lens refracts, and the labels are drawn on the lens undistorted
    dp.plainTarget = lens ? h->comp.rtv.Get() : nullptr;
    if (shapes && shape_count > 0) h->glass.Draw(c, dp, AsCpp(shapes), shape_count, mat);
    if (lens)
    {
        dp.plainTarget = nullptr;
        dp.layer = lg::Layer::Lens;
        dp.backdrop = h->comp.srv.Get();
        h->glass.Draw(c, dp, AsCpp(lenses), lens_count, mat);
    }
    hr = h->swap->Present((h->flags & LG_HOST_NO_VSYNC) ? 0 : 1, 0);
    if (FAILED(hr)) return SetError(hr, "lg_host_render: Present");
    return 0;
}

} // extern "C"
