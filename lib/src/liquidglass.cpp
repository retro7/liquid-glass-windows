// Liquid Glass for Windows - library implementation (Direct3D 11)
// https://github.com/retro7/liquid-glass-windows - MIT License

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "liquidglass.h"

#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

namespace lg
{
namespace
{

const char kShaderSource[] =
#include "liquidglass_shaders.hlsl"
    ;

constexpr int kLevels = 3;
constexpr int kMaxShapes = 8;

struct FrameCB
{
    float view[4], scale[4], pointer[4], optics[4], material[4], accent[4], ink[4], model[4], darkTint[4], lightTint[4];
};
struct ShapeGPU
{
    float box[4], a[4], b[4], c[4];
};
struct ClusterCB
{
    float bounds[4];
    float info[4];
    ShapeGPU shapes[kMaxShapes];
};

struct Target
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    int w = 0, h = 0;
};

template <class T> T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

} // namespace

struct Renderer::Impl
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11VertexShader> vsFull, vsGlass;
    ComPtr<ID3D11PixelShader> psDown, psUp, psBlit, psGlass, psGlass2; // psGlass2 also writes DrawParams::plainTarget
    ComPtr<ID3D11Buffer> cbFrame, cbPass;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> bsPremul;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11DepthStencilState> dsOff;

    Target down[kLevels + 1], up[kLevels]; // index 0 unused
    int chainW = 0, chainH = 0;
    ComPtr<ID3D11ShaderResourceView> backdrop;
    std::string error;

    HRESULT Fail(const char* what, HRESULT hr, const char* detail = nullptr)
    {
        char buf[512];
        snprintf(buf, sizeof buf, "%s failed (hr=0x%08X)%s%s", what, (unsigned)hr, detail ? ": " : "", detail ? detail : "");
        error = buf;
        return hr;
    }

    HRESULT Compile(const std::string& src, const char* entry, const char* target, ComPtr<ID3DBlob>& code)
    {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(src.data(), src.size(), "liquidglass_shaders.hlsl", nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &err);
        if (FAILED(hr)) return Fail(entry, hr, err ? (const char*)err->GetBufferPointer() : nullptr);
        return S_OK;
    }

    HRESULT MakeTarget(Target& t, int w, int h)
    {
        t = Target{};
        t.w = w;
        t.h = h;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = dev->CreateTexture2D(&td, nullptr, &t.tex);
        if (FAILED(hr)) return Fail("CreateTexture2D (blur level)", hr);
        if (FAILED(hr = dev->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv))) return Fail("CreateRenderTargetView", hr);
        if (FAILED(hr = dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv))) return Fail("CreateShaderResourceView", hr);
        return S_OK;
    }

    void CommonState(ID3D11DeviceContext* c)
    {
        c->IASetInputLayout(nullptr);
        c->GSSetShader(nullptr, nullptr, 0);
        c->HSSetShader(nullptr, nullptr, 0);
        c->DSSetShader(nullptr, nullptr, 0);
        ID3D11Buffer* cbs[2] = {cbFrame.Get(), cbPass.Get()};
        c->VSSetConstantBuffers(0, 2, cbs);
        c->PSSetConstantBuffers(0, 2, cbs);
        ID3D11SamplerState* s = sampler.Get();
        c->PSSetSamplers(0, 1, &s);
        c->RSSetState(rs.Get());
        c->OMSetDepthStencilState(dsOff.Get(), 0);
    }

    static void Unbind(ID3D11DeviceContext* c)
    {
        ID3D11ShaderResourceView* none[4] = {};
        c->PSSetShaderResources(0, 4, none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
    }

    static void Bind(ID3D11DeviceContext* c, ID3D11RenderTargetView* rtv, int w, int h, ID3D11ShaderResourceView* s0,
                     ID3D11ShaderResourceView* s1 = nullptr, ID3D11ShaderResourceView* s2 = nullptr,
                     ID3D11ShaderResourceView* s3 = nullptr)
    {
        Unbind(c);
        c->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
        c->RSSetViewports(1, &vp);
        ID3D11ShaderResourceView* srvs[4] = {s0, s1, s2, s3};
        c->PSSetShaderResources(0, 4, srvs);
    }
};

Renderer::Renderer() : m_(new Impl) {}
Renderer::~Renderer()
{
    delete m_;
}

void Renderer::Shutdown()
{
    std::string keep = m_->error;
    *m_ = Impl{};
    m_->error = keep;
}

int Renderer::Levels() { return kLevels; }

const char* Renderer::LastError() const { return m_->error.c_str(); }

ID3D11Texture2D* Renderer::BlurLevel(int level) const
{
    return (level >= 1 && level <= kLevels) ? m_->down[level].tex.Get() : nullptr;
}

ID3D11ShaderResourceView* Renderer::Blurred() const { return m_->up[1].srv.Get(); }

HRESULT Renderer::Initialize(ID3D11Device* device, const char* shaderSource)
{
    Shutdown();
    auto& m = *m_;
    m.error.clear();
    if (!device) return m.Fail("Initialize", E_INVALIDARG, "device is null");
    m.dev = device;

    // The embedded source (and the file it comes from) is wrapped in raw-string delimiters;
    // strip them if a caller passes that file as it is.
    std::string src = shaderSource ? shaderSource : kShaderSource;
    const std::string open = "R\"LGHLSL(", close = ")LGHLSL\"";
    if (size_t a = src.find(open); a != std::string::npos && src.find_first_not_of(" \t\r\n") == a)
    {
        src.erase(0, a + open.size());
        if (size_t b = src.rfind(close); b != std::string::npos) src.erase(b);
    }

    HRESULT hr;
    ComPtr<ID3DBlob> vsF, vsG, psD, psU, psB, psG;
    if (FAILED(hr = m.Compile(src, "VS_Full", "vs_5_0", vsF))) return hr;
    if (FAILED(hr = m.Compile(src, "VS_Glass", "vs_5_0", vsG))) return hr;
    if (FAILED(hr = m.Compile(src, "PS_Down", "ps_5_0", psD))) return hr;
    if (FAILED(hr = m.Compile(src, "PS_Up", "ps_5_0", psU))) return hr;
    if (FAILED(hr = m.Compile(src, "PS_Blit", "ps_5_0", psB))) return hr;
    if (FAILED(hr = m.Compile(src, "PS_Glass", "ps_5_0", psG))) return hr;
    ComPtr<ID3DBlob> psG2;
    if (FAILED(hr = m.Compile(src, "PS_Glass2", "ps_5_0", psG2))) return hr;
    auto* d = m.dev.Get();
    if (FAILED(hr = d->CreateVertexShader(vsF->GetBufferPointer(), vsF->GetBufferSize(), nullptr, &m.vsFull))) return m.Fail("CreateVertexShader", hr);
    if (FAILED(hr = d->CreateVertexShader(vsG->GetBufferPointer(), vsG->GetBufferSize(), nullptr, &m.vsGlass))) return m.Fail("CreateVertexShader", hr);
    if (FAILED(hr = d->CreatePixelShader(psD->GetBufferPointer(), psD->GetBufferSize(), nullptr, &m.psDown))) return m.Fail("CreatePixelShader", hr);
    if (FAILED(hr = d->CreatePixelShader(psU->GetBufferPointer(), psU->GetBufferSize(), nullptr, &m.psUp))) return m.Fail("CreatePixelShader", hr);
    if (FAILED(hr = d->CreatePixelShader(psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &m.psBlit))) return m.Fail("CreatePixelShader", hr);
    if (FAILED(hr = d->CreatePixelShader(psG->GetBufferPointer(), psG->GetBufferSize(), nullptr, &m.psGlass))) return m.Fail("CreatePixelShader", hr);
    if (FAILED(hr = d->CreatePixelShader(psG2->GetBufferPointer(), psG2->GetBufferSize(), nullptr, &m.psGlass2))) return m.Fail("CreatePixelShader", hr);

    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(FrameCB);
    if (FAILED(hr = d->CreateBuffer(&bd, nullptr, &m.cbFrame))) return m.Fail("CreateBuffer", hr);
    bd.ByteWidth = sizeof(ClusterCB);
    if (FAILED(hr = d->CreateBuffer(&bd, nullptr, &m.cbPass))) return m.Fail("CreateBuffer", hr);

    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(hr = d->CreateSamplerState(&smp, &m.sampler))) return m.Fail("CreateSamplerState", hr);

    D3D11_BLEND_DESC bl{};
    auto& rt = bl.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(hr = d->CreateBlendState(&bl, &m.bsPremul))) return m.Fail("CreateBlendState", hr);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(hr = d->CreateRasterizerState(&rd, &m.rs))) return m.Fail("CreateRasterizerState", hr);

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    if (FAILED(hr = d->CreateDepthStencilState(&dd, &m.dsOff))) return m.Fail("CreateDepthStencilState", hr);
    return S_OK;
}

HRESULT Renderer::PrepareBackdrop(ID3D11DeviceContext* c, ID3D11ShaderResourceView* backdrop, int width, int height,
                                  float frost, float scale)
{
    auto& m = *m_;
    if (!m.dev) return m.Fail("PrepareBackdrop", E_UNEXPECTED, "call Initialize first");
    if (!c || !backdrop || width <= 0 || height <= 0) return m.Fail("PrepareBackdrop", E_INVALIDARG);
    m.backdrop = backdrop;

    if (width != m.chainW || height != m.chainH)
    {
        m.chainW = m.chainH = 0;
        for (int i = 1; i <= kLevels; i++)
        {
            int w = std::max(1, width >> i), h = std::max(1, height >> i);
            HRESULT hr = m.MakeTarget(m.down[i], w, h);
            if (FAILED(hr)) return hr;
            if (i < kLevels && FAILED(hr = m.MakeTarget(m.up[i], w, h))) return hr;
        }
        m.chainW = width;
        m.chainH = height;
    }

    m.CommonState(c);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(m.vsFull.Get(), nullptr, 0);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);

    const float offset = (0.90f + 0.90f * clampv(frost, 0.f, 1.f)) * std::max(1.f, sqrtf(scale));
    ClusterCB cb{};
    ID3D11ShaderResourceView* src = backdrop;
    c->PSSetShader(m.psDown.Get(), nullptr, 0);
    for (int i = 1; i <= kLevels; i++)
    {
        cb.bounds[0] = 0.5f / m.down[i].w;
        cb.bounds[1] = 0.5f / m.down[i].h;
        cb.bounds[2] = offset;
        c->UpdateSubresource(m.cbPass.Get(), 0, nullptr, &cb, 0, 0);
        Impl::Bind(c, m.down[i].rtv.Get(), m.down[i].w, m.down[i].h, src);
        c->Draw(3, 0);
        src = m.down[i].srv.Get();
    }
    c->PSSetShader(m.psUp.Get(), nullptr, 0);
    for (int i = kLevels - 1; i >= 1; i--)
    {
        const Target& from = (i == kLevels - 1) ? m.down[kLevels] : m.up[i + 1];
        cb.bounds[0] = 0.5f / from.w;
        cb.bounds[1] = 0.5f / from.h;
        cb.bounds[2] = offset;
        c->UpdateSubresource(m.cbPass.Get(), 0, nullptr, &cb, 0, 0);
        Impl::Bind(c, m.up[i].rtv.Get(), m.up[i].w, m.up[i].h, src);
        c->Draw(3, 0);
        src = m.up[i].srv.Get();
    }
    Impl::Unbind(c);
    return S_OK;
}

void Renderer::Blit(ID3D11DeviceContext* c, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, int width,
                    int height, const float uvScaleOffset[4])
{
    auto& m = *m_;
    if (!m.dev || !c || !source || !target) return;
    m.CommonState(c);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(m.vsFull.Get(), nullptr, 0);
    c->PSSetShader(m.psBlit.Get(), nullptr, 0);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ClusterCB cb{};
    const float ident[4] = {1, 1, 0, 0};
    const float* so = uvScaleOffset ? uvScaleOffset : ident;
    for (int i = 0; i < 4; i++) cb.bounds[i] = so[i];
    c->UpdateSubresource(m.cbPass.Get(), 0, nullptr, &cb, 0, 0);
    Impl::Bind(c, target, width, height, source);
    c->Draw(3, 0);
    Impl::Unbind(c);
}

int Renderer::Draw(ID3D11DeviceContext* c, const DrawParams& p, const Shape* shapes, int count, const Material& mat,
                   Rect* outRects, int maxRects)
{
    auto& m = *m_;
    if (!m.dev || !c || !p.target || p.width <= 0 || p.height <= 0 || count <= 0 || !shapes) return 0;
    ID3D11ShaderResourceView* backdrop = p.backdrop ? p.backdrop : m.backdrop.Get();
    if (!backdrop || !m.chainW)
    {
        m.Fail("Draw", E_UNEXPECTED, "call PrepareBackdrop first");
        return 0;
    }
    const float s = p.scale > 0 ? p.scale : 1.f;

    FrameCB f{};
    f.view[0] = (float)p.width;
    f.view[1] = (float)p.height;
    f.view[2] = 1.f / p.width;
    f.view[3] = 1.f / p.height;
    f.scale[0] = s;
    f.pointer[0] = mat.pointer[0];
    f.pointer[1] = mat.pointer[1];
    f.pointer[2] = mat.lightDir[0];
    f.pointer[3] = mat.lightDir[1];
    f.optics[0] = mat.refraction;
    f.optics[1] = mat.falloff;
    f.optics[3] = mat.dispersion;
    f.material[0] = mat.tint;
    f.material[1] = mat.saturation;
    f.material[2] = mat.specular;
    f.material[3] = mat.shadow;
    for (int i = 0; i < 4; i++) f.accent[i] = mat.accent[i];
    for (int i = 0; i < 3; i++) f.ink[i] = mat.ink[i];
    f.model[0] = mat.refractionModel == Refraction::Snell ? 1.f : 0.f;
    f.model[1] = std::max(mat.ior, 1.0001f);
    f.model[2] = std::max(mat.thickness, 0.f);
    f.model[3] = mat.edgeDarkening;
    for (int i = 0; i < 3; i++) { f.darkTint[i] = mat.darkTint[i]; f.lightTint[i] = mat.lightTint[i]; }
    c->UpdateSubresource(m.cbFrame.Get(), 0, nullptr, &f, 0, 0);

    // Group the shapes that are close enough to flow into each other. Shapes are ordered by
    // merge distance first, because the smooth union starts from the first shape of a group.
    const int n = std::min(count, 64);
    int order[64], group[64];
    for (int i = 0; i < n; i++) order[i] = i;
    std::stable_sort(order, order + n, [&](int a, int b) { return shapes[a].merge < shapes[b].merge; });
    for (int i = 0; i < n; i++) group[i] = i;
    auto gap = [&](const Shape& a, const Shape& b)
    {
        float dx = std::max(0.f, fabsf(a.x - b.x) - (a.halfWidth + b.halfWidth));
        float dy = std::max(0.f, fabsf(a.y - b.y) - (a.halfHeight + b.halfHeight));
        return sqrtf(dx * dx + dy * dy);
    };
    for (bool changed = true; changed;)
    {
        changed = false;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
            {
                const Shape& a = shapes[order[i]];
                const Shape& b = shapes[order[j]];
                if (group[i] != group[j] && gap(a, b) < std::max(a.merge, b.merge) + 2 * s)
                {
                    int from = std::max(group[i], group[j]), to = std::min(group[i], group[j]);
                    for (int q = 0; q < n; q++)
                        if (group[q] == from) group[q] = to;
                    changed = true;
                }
            }
    }

    m.CommonState(c);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->VSSetShader(m.vsGlass.Get(), nullptr, 0);
    c->PSSetShader(p.plainTarget ? m.psGlass2.Get() : m.psGlass.Get(), nullptr, 0);
    c->OMSetBlendState(m.bsPremul.Get(), nullptr, 0xffffffff);
    Impl::Bind(c, p.target, p.width, p.height, backdrop, m.up[1].srv.Get(), p.overlay, m.down[1].srv.Get());
    if (p.plainTarget)
    {
        ID3D11RenderTargetView* both[2] = {p.target, p.plainTarget};
        c->OMSetRenderTargets(2, both, nullptr);
    }

    int drawn = 0;
    const float margin = 50 * s; // smooth-union bulge + shadow reach
    for (int gi = 0; gi < n; gi++)
    {
        ClusterCB cb{};
        int cn = 0;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int i = 0; i < n && cn < kMaxShapes; i++)
        {
            if (group[i] != gi) continue;
            const Shape& sh = shapes[order[i]];
            x0 = std::min(x0, sh.x - sh.halfWidth);
            y0 = std::min(y0, sh.y - sh.halfHeight);
            x1 = std::max(x1, sh.x + sh.halfWidth);
            y1 = std::max(y1, sh.y + sh.halfHeight);
            const float inr = std::min(sh.halfWidth, sh.halfHeight);
            const float bezel = sh.bezel > 0 ? sh.bezel : mat.bezel;
            ShapeGPU& o = cb.shapes[cn++];
            o.box[0] = sh.x; o.box[1] = sh.y; o.box[2] = sh.halfWidth; o.box[3] = sh.halfHeight;
            o.a[0] = std::min(sh.radius, inr); o.a[1] = sh.cornerExponent; o.a[2] = sh.merge; o.a[3] = sh.frost;
            o.b[0] = sh.tint; o.b[1] = sh.refraction; o.b[2] = sh.magnify; o.b[3] = sh.press;
            o.c[0] = std::min(bezel, 0.85f * inr); // the bezel never exceeds the shape itself
            o.c[1] = sh.polarity; o.c[2] = sh.rim; o.c[3] = sh.dispersion;
        }
        if (!cn) continue;
        cb.bounds[0] = clampv(floorf(x0 - margin), 0.f, (float)p.width);
        cb.bounds[1] = clampv(floorf(y0 - margin), 0.f, (float)p.height);
        cb.bounds[2] = clampv(ceilf(x1 + margin), 0.f, (float)p.width);
        cb.bounds[3] = clampv(ceilf(y1 + margin), 0.f, (float)p.height);
        if (cb.bounds[2] <= cb.bounds[0] || cb.bounds[3] <= cb.bounds[1]) continue;
        cb.info[0] = (float)cn;
        cb.info[1] = p.opacity;
        cb.info[2] = p.layer == Layer::Lens ? 1.f : 0.f;
        cb.info[3] = p.premultipliedSrgbOutput ? 1.f : 0.f;
        c->UpdateSubresource(m.cbPass.Get(), 0, nullptr, &cb, 0, 0);
        c->Draw(4, 0);
        if (outRects && drawn < maxRects)
            outRects[drawn] = Rect{(int)cb.bounds[0], (int)cb.bounds[1], (int)cb.bounds[2], (int)cb.bounds[3]};
        drawn++;
    }
    Impl::Unbind(c);
    return drawn;
}

Material MaterialFor(Look look)
{
    Material m;
    if (look == Look::Ios26)
    {
        // estimate: iOS 27 added the darkened edge and brightened the highlights
        m.edgeDarkening = 0.0f;
        m.specular = 0.8f;
    }
    return m;
}

float FrostFor(Look look, float ios27Frost)
{
    return look == Look::Ios26 ? ios27Frost * 0.8f : ios27Frost; // estimate: iOS 27 diffuses more
}

} // namespace lg
