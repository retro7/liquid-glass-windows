// Liquid Glass demo for Windows - Win32 + Direct3D 11 + Direct2D/DirectWrite.
//
// Two modes share one renderer:
//   window mode  : the glass floats over a page this program draws itself
//   desktop mode : (--desktop) a click-through, always-on-top transparent window; the glass
//                  refracts the real desktop, captured with the Desktop Duplication API
//
// The glass itself comes from the Liquid Glass library (lib/), used here exactly as any other
// program would use it. Frame pipeline (linear colour, sRGB render targets):
//   1. scene      : page + wallpaper, or a copy of the captured desktop   -> sceneRT (full res)
//   2. blur       : lg::Renderer::PrepareBackdrop                         -> the library's blur chain
//   3. base glass : lg::Renderer::Draw, UI layer composited on top        -> back buffer
//   4. lens glass : (only while a control is held) a Lens layer over 3    -> back buffer
//
// The UI text layer is only re-rasterised by Direct2D when it changes, and nothing is
// presented while nothing is animating (and, in desktop mode, the desktop is unchanged).

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <d3d11_1.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite.h>
#include <dcomp.h>
#include <wincodec.h>
#include <psapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "liquidglass.h"

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

// ------------------------------------------------------------------ helpers

template <class T> static T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float smooth(float e0, float e1, float x)
{
    float t = clampv((x - e0) / (e1 - e0), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

static bool g_quiet = false;
static std::wstring g_errPath = L"liquidglass_error.txt";

[[noreturn]] static void Fail(const char* what, HRESULT hr, const char* detail = nullptr)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s failed (hr=0x%08X)\n%s", what, (unsigned)hr, detail ? detail : "");
    if (g_quiet)
    {
        if (FILE* f = _wfopen(g_errPath.c_str(), L"wb")) { fputs(buf, f); fclose(f); }
    }
    else
        MessageBoxA(nullptr, buf, "Liquid Glass", MB_ICONERROR | MB_TOPMOST);
    ExitProcess(1);
}
#define CHK(expr) do { HRESULT _hr = (expr); if (FAILED(_hr)) Fail(#expr, _hr); } while (0)

static double Now()
{
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

struct RectF
{
    float x, y, w, h;
    bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    float cx() const { return x + w * 0.5f; }
    float cy() const { return y + h * 0.5f; }
};

struct Spring
{
    float x = 0, v = 0, target = 0, k = 260, d = 22, eps = 0.002f;
    void step(float dt) { v += (-k * (x - target) - d * v) * dt; x += v * dt; }
    bool active() const { return fabsf(x - target) > eps || fabsf(v) > eps * 4; }
    void snap(float t) { x = target = t; v = 0; }
};

struct RT
{
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    int w = 0, h = 0;
};

// CPU-side glass shape, in DIPs.
struct Shape
{
    float cx, cy, hx, hy;
    float radius, n, k;
    float frost, tint, refr, lens, press;
    float bezelMul, pol;
    float bezelAbs; // > 0: bezel width in DIPs, ignoring the slider
    float rim;      // edge highlight strength
    float dispAdd;  // extra dispersion on top of the slider
};

// Constant buffers of the demo's own shaders (the glass has its own, inside the library).
struct FrameCB
{
    float view[4], time[4], wall[4], content[4];
};
struct RectCB
{
    float bounds[4];
};

struct Params { float refr, bezel, frost, disp, tint, accent; };
// Tab bar proportions follow the iOS 27 tab bar (62 pt tall, 68.7 pt per item, 8 pt end padding),
// scaled by 1.09 so the bar is 67.5 DIPs tall.
static const int kTabN = 5;
static const float kTabItem = 75, kTabPad = 9, kTabW = kTabN * kTabItem + 2 * kTabPad, kTabH = 67.5f;
static const wchar_t* kTabNames[kTabN] = {L"Regular", L"Clear", L"Tinted", L"Prism", L"Frosted"};
static const Params kPresets[kTabN] = {
    {1.00f, 11.f, 0.32f, 0.03f, 0.72f, 0.f}, // Regular: fitted to iOS 27 recordings (glass slider near More Clear)
    {1.10f, 12.f, 0.00f, 0.04f, 0.20f, 0.f}, // Clear
    {1.00f, 11.f, 0.45f, 0.03f, 0.80f, 1.f}, // Tinted
    {1.40f, 18.f, 0.08f, 0.14f, 0.35f, 0.f}, // Prism
    {0.90f, 11.f, 1.00f, 0.02f, 0.82f, 0.f}, // Frosted
};
static const wchar_t* kSliderName[5] = {L"Refraction", L"Bezel width", L"Frost", L"Dispersion", L"Tint"};
static const float kSliderLo[5] = {0.f, 4.f, 0.f, 0.f, 0.f};
static const float kSliderHi[5] = {2.2f, 30.f, 1.f, 0.30f, 0.95f};
static float* SliderPtr(Params& p, int i)
{
    float* v[5] = {&p.refr, &p.bezel, &p.frost, &p.disp, &p.tint};
    return v[i];
}

struct GpuTimer
{
    static const int N = 4;
    ComPtr<ID3D11Query> dj[N], t0[N], t1[N];
    int idx = 0, issued = 0;
    bool manual = false; // benchmark mode: caller reads every frame
    double lastMs = 0, sumMs = 0;
    int samples = 0;
    void init(ID3D11Device* dev)
    {
        D3D11_QUERY_DESC a{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, b{D3D11_QUERY_TIMESTAMP, 0};
        for (int i = 0; i < N; i++)
        {
            dev->CreateQuery(&a, &dj[i]);
            dev->CreateQuery(&b, &t0[i]);
            dev->CreateQuery(&b, &t1[i]);
        }
    }
    void read(ID3D11DeviceContext* c, int i, UINT flags, bool block = false)
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
        UINT64 a = 0, b = 0;
        auto get = [&](ID3D11Query* q, void* p, UINT n)
        {
            for (int tries = 0; tries < 200000; tries++)
            {
                HRESULT hr = c->GetData(q, p, n, flags);
                if (hr == S_OK) return true;
                if (!block || FAILED(hr)) return false;
                YieldProcessor();
            }
            return false;
        };
        if (!get(dj[i].Get(), &d, sizeof d)) return;
        if (!get(t0[i].Get(), &a, sizeof a)) return;
        if (!get(t1[i].Get(), &b, sizeof b)) return;
        if (d.Disjoint || d.Frequency == 0 || b < a) return;
        lastMs = (double)(b - a) / (double)d.Frequency * 1000.0;
        sumMs += lastMs;
        samples++;
    }
    void begin(ID3D11DeviceContext* c)
    {
        if (!dj[0]) return;
        if (issued >= N && !manual) read(c, idx, D3D11_ASYNC_GETDATA_DONOTFLUSH); // oldest slot, about to be reused
        c->Begin(dj[idx].Get());
        c->End(t0[idx].Get());
    }
    void end(ID3D11DeviceContext* c)
    {
        if (!dj[0]) return;
        c->End(t1[idx].Get());
        c->End(dj[idx].Get());
        idx = (idx + 1) % N;
        issued++;
    }
};

enum DragMode { DragNone, DragBlob, DragTab, DragSlider, DragScroll, DragButton };
enum Element { ElHud, ElTop, ElTab, ElPlay, ElCard, ElCount };
enum Act { ActAppearance, ActBackground, ActGpu, ActDesktop, ActWindow, ActPanel, ActClose, ActPlay };

struct App
{
    HWND hwnd = nullptr;
    float scale = 1;
    int vw = 0, vh = 0;
    std::wstring adapterName, shaderPath, libShaderPath, wallPath;
    bool highPerf = true; // window mode: discrete GPU by default, switchable while running
    bool debugLayer = false;
    int gpuCount = 1;

    // mode
    bool overlay = false;   // desktop mode
    bool composite = false; // desktop mode rendered into an opaque image (screenshots / benchmarks)
    bool plain = false;     // test aid: only the tab bar over the bare wallpaper at 1:1
    bool offscreen = false;
    HMONITOR mon = nullptr;
    RECT monRect{};
    RectF safe{}; // layout area in DIPs (the monitor's work area in desktop mode)
    bool clickThrough = true;

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain2> swap;
    HANDLE waitable = nullptr;
    ComPtr<ID3D11Texture2D> backTex;
    ComPtr<ID3D11RenderTargetView> backRTV, backRTVRaw; // sRGB view / plain UNORM view
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> dcompVisual;
    ComPtr<IDXGIOutput1> output;
    ComPtr<IDXGIOutputDuplication> dupl;
    double duplRetryT = 0;
    bool haveDesktop = false;
    // Presenting makes the duplication API report a new, full-window "dirty" frame even though
    // this window is excluded from the image. To avoid redrawing forever, such an ambiguous
    // frame is checked on the GPU: an occlusion query counts the pixels under the glass that
    // really differ from what the glass is showing.
    std::vector<RECT> curRects, prevRects, sentRects;
    bool selfPending = false, firstPresent = true;
    bool sceneIsShown = false; // scene is the image the glass currently shows; sceneAlt is free
    ComPtr<ID3D11Query> diffQuery;
    ComPtr<ID3D11PixelShader> psDiff;
    ComPtr<ID3D11BlendState> bsNoWrite;
    bool diffPending = false, diffAgain = false;
    double busyUntil = 0;
    int diffsIssued = 0, diffsChanged = 0, skippedFrames = 0, changedRun = 0;
    int echoFrames = 0;
    int desktopFrames = 0, renderedFrames = 0;

    RT scene, sceneAlt, comp, bare, ui, uiSel, content; // bare: the base glass without the UI layer
    lg::Renderer glass; // blur chain + glass, from the library
    ComPtr<ID3D11ShaderResourceView> wallSRV;
    int wallW = 0, wallH = 0;

    // backdrop luminance probe (drives the automatic light/dark appearance)
    ComPtr<ID3D11Texture2D> probeTex;
    int probeW = 0, probeH = 0, probeState = 0;
    double probeT = 0;
    bool probeValid = false, polSnapped = false, sceneDirty = true;
    bool probeBlocking = false; // screenshots only: wait for the read-back so the result is deterministic
    float luma[ElCount] = {};

    ComPtr<ID3D11VertexShader> vsFull, vsRect;
    ComPtr<ID3D11PixelShader> psScene;
    ComPtr<ID3D11Buffer> cbFrame, cbPass;
    ComPtr<ID3D11SamplerState> sLin;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11DepthStencilState> dsOff;
    GpuTimer timer;

    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1DeviceContext> d2d;
    ComPtr<ID2D1Bitmap1> uiBmp, uiSelBmp;
    ComPtr<ID2D1StrokeStyle> roundStroke;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDWriteTextFormat> fHud, fIcon, fAuto, fTab, fCardTitle, fLabel, fValue;
    std::wstring iconFont = L"Segoe Fluent Icons";

    // layout (DIPs)
    RectF rHud{}, rTop{}, rTab{}, rPlay{}, rCard{};
    float contentW = 1040, contentH = 2800;

    // state
    Params cur = kPresets[0], tgt = kPresets[0];
    int tabSel = 0;
    int appearance = 0; // 0 automatic, 1 dark glass, 2 light glass
    bool playing = true, panelOn = true;
    int bgMode = 0; // 0 wallpaper, 1 aurora
    float time = 0;
    float scrollPos = 0, scrollTarget = 0, scrollVel = 0, autoDir = 1;
    float lx = 0, ly = 0, lxT = 0, lyT = 0; // pointer position as -0.5..0.5, steers the highlights
    Spring blobX, blobY, lensX, lensAmt, sLensAmt, cardT, press[5], pol[ElCount];
    bool blobPlaced = false;

    // input
    DragMode drag = DragNone;
    float mx = -1000, my = -1000;
    float grabX = 0, grabY = 0, dragStartY = 0, scrollStart = 0;
    int sliderIdx = 0, pressedBtn = -1, hoverBtn = -1;
    bool forceLens = false, forceSLens = false;
    int look = 0;                     // 0 = iOS 27 (measured), 1 = iOS 26 (estimate); V toggles
    bool snell = false;               // Snell refraction model instead of the tuned profile; R toggles
    float ior = 1.5f, thickness = 1.8f;
    // tuning aids (command line): override the material without rebuilding; < 0 = keep
    float falloff = 1.35f, edgeOverride = -1, specOverride = -1, satOverride = -1, barRim = 0.10f, darkTintOverride = -1;
    bool tabContent = true;           // --no-tab-content: bare glass, for comparisons with recordings
    float tabPosX = -1, tabPosY = -1, tabSizeW = 0, tabSizeH = 0; // --tab-pos x,y[,w,h]: tab bar in pixels (comparisons)

    // frame bookkeeping
    bool uiDirty = true, maskDirty = true, idleShown = false, inSizeMove = false;
    int redraw = 3;
    double lastT = 0, fpsT0 = 0;
    int fpsFrames = 0;
    float fps = 0, gpuMs = 0;
    double cpuMsSum = 0;
    int cpuSamples = 0;
};
static App g;

// Buttons in the top-right capsule, left to right. The GPU switch only exists in window
// mode on machines with more than one GPU (desktop mode must use the monitor's own GPU).
static int TopActs(Act* out)
{
    int n = 0;
    out[n++] = ActAppearance;
    if (g.overlay)
    {
        out[n++] = ActWindow;
        out[n++] = ActPanel;
        out[n++] = ActClose;
    }
    else
    {
        out[n++] = ActBackground;
        if (g.gpuCount > 1) out[n++] = ActGpu;
        out[n++] = ActDesktop;
        out[n++] = ActPanel;
    }
    return n;
}
static int TopCount() { Act a[8]; return TopActs(a); }
static Act TopAct(int i) { Act a[8]; int n = TopActs(a); return a[clampv(i, 0, n - 1)]; }
static int PanelButtonIndex()
{
    Act a[8];
    int n = TopActs(a);
    for (int i = 0; i < n; i++)
        if (a[i] == ActPanel) return i;
    return n - 1;
}
static const int kPlayBtn = 99; // the round button beside the tab bar
// ------------------------------------------------------------------ device

static RT MakeRT(int w, int h, DXGI_FORMAT texFmt, DXGI_FORMAT viewFmt)
{
    RT rt;
    rt.w = w;
    rt.h = h;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = texFmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    CHK(g.dev->CreateTexture2D(&td, nullptr, &rt.tex));
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = viewFmt;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    CHK(g.dev->CreateRenderTargetView(rt.tex.Get(), &rd, &rt.rtv));
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = viewFmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    CHK(g.dev->CreateShaderResourceView(rt.tex.Get(), &sd, &rt.srv));
    return rt;
}

static ComPtr<ID3DBlob> Compile(const std::string& src, const char* entry, const char* target)
{
    ComPtr<ID3DBlob> code, err;
    HRESULT hr = D3DCompile(src.data(), src.size(), "demo_shaders.hlsl", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &err);
    if (FAILED(hr)) Fail(entry, hr, err ? (const char*)err->GetBufferPointer() : "");
    return code;
}

static std::string ReadTextFile(const std::wstring& path)
{
    std::string s;
    if (FILE* f = _wfopen(path.c_str(), L"rb"))
    {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
        fclose(f);
    }
    return s;
}

static std::string LoadShaderSource(const std::wstring& overridePath)
{
    if (!overridePath.empty())
    {
        if (FILE* f = _wfopen(overridePath.c_str(), L"rb"))
        {
            std::string s;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
            fclose(f);
            return s;
        }
    }
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!r) Fail("FindResource(shaders)", HRESULT_FROM_WIN32(GetLastError()));
    HGLOBAL h = LoadResource(nullptr, r);
    return std::string((const char*)LockResource(h), SizeofResource(nullptr, r));
}

static void CreateDevice(bool highPerf, bool debug, const std::wstring& shaderPath)
{
    ComPtr<IDXGIFactory2> fac;
    CHK(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    ComPtr<IDXGIAdapter1> adapter;
    if (g.overlay)
    {
        // Desktop duplication only works from the adapter that drives the monitor.
        for (UINT i = 0; !adapter; i++)
        {
            ComPtr<IDXGIAdapter1> a;
            if (fac->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT j = 0;; j++)
            {
                ComPtr<IDXGIOutput> o;
                if (a->EnumOutputs(j, &o) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od{};
                o->GetDesc(&od);
                if (od.Monitor == g.mon)
                {
                    adapter = a;
                    o.As(&g.output);
                    break;
                }
            }
        }
        if (!adapter || !g.output) Fail("find the adapter that drives this monitor", E_FAIL);
    }
    else
    {
        // ask for the discrete or the integrated GPU by name of preference; if the factory is
        // too old to know the difference, the default adapter is used
        ComPtr<IDXGIFactory6> f6;
        if (SUCCEEDED(fac.As(&f6)))
            f6->EnumAdapterByGpuPreference(0, highPerf ? DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE : DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                                           IID_PPV_ARGS(&adapter));
    }
    g.gpuCount = 0;
    for (UINT i = 0;; i++)
    {
        ComPtr<IDXGIAdapter1> a;
        if (fac->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d1{};
        a->GetDesc1(&d1);
        if (!(d1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) g.gpuCount++;
    }
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | (debug ? D3D11_CREATE_DEVICE_DEBUG : 0);
    D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_DRIVER_TYPE dt = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    HRESULT hr = D3D11CreateDevice(adapter.Get(), dt, nullptr, flags, fls, 2, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx);
    if (hr == E_INVALIDARG)
        hr = D3D11CreateDevice(adapter.Get(), dt, nullptr, flags, fls + 1, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx);
    if (FAILED(hr)) Fail("D3D11CreateDevice", hr);

    ComPtr<IDXGIDevice1> dxgiDev;
    CHK(g.dev.As(&dxgiDev));
    ComPtr<IDXGIAdapter> ad;
    CHK(dxgiDev->GetAdapter(&ad));
    DXGI_ADAPTER_DESC adesc{};
    ad->GetDesc(&adesc);
    g.adapterName = adesc.Description;
    ComPtr<IDXGIFactory2> fac2;
    CHK(ad->GetParent(IID_PPV_ARGS(&fac2)));

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> sc1;
    if (g.overlay)
    {
        // Per-pixel transparent window: a premultiplied-alpha swap chain shown through DirectComposition.
        sd.Width = g.monRect.right - g.monRect.left;
        sd.Height = g.monRect.bottom - g.monRect.top - 1;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; // dirty-rect presents are only valid with this effect
        CHK(fac2->CreateSwapChainForComposition(g.dev.Get(), &sd, nullptr, &sc1));
        CHK(DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&g.dcomp)));
        CHK(g.dcomp->CreateTargetForHwnd(g.hwnd, TRUE, &g.dcompTarget));
        CHK(g.dcomp->CreateVisual(&g.dcompVisual));
        CHK(g.dcompVisual->SetContent(sc1.Get()));
        CHK(g.dcompTarget->SetRoot(g.dcompVisual.Get()));
        CHK(g.dcomp->Commit());
    }
    else
    {
        sd.Scaling = DXGI_SCALING_NONE;
        sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        CHK(fac2->CreateSwapChainForHwnd(g.dev.Get(), g.hwnd, &sd, nullptr, nullptr, &sc1));
        fac2->MakeWindowAssociation(g.hwnd, DXGI_MWA_NO_ALT_ENTER);
    }
    CHK(sc1.As(&g.swap));
    g.swap->SetMaximumFrameLatency(1);
    g.waitable = g.swap->GetFrameLatencyWaitableObject();

    // the demo's own shaders: page/wallpaper scene and desktop change detection
    std::string src = LoadShaderSource(shaderPath);
    auto vsF = Compile(src, "VS_Full", "vs_5_0");
    auto vsR = Compile(src, "VS_Rect", "vs_5_0");
    auto psS = Compile(src, "PS_Scene", "ps_5_0");
    auto psX = Compile(src, "PS_Diff", "ps_5_0");
    CHK(g.dev->CreateVertexShader(vsF->GetBufferPointer(), vsF->GetBufferSize(), nullptr, &g.vsFull));
    CHK(g.dev->CreateVertexShader(vsR->GetBufferPointer(), vsR->GetBufferSize(), nullptr, &g.vsRect));
    CHK(g.dev->CreatePixelShader(psS->GetBufferPointer(), psS->GetBufferSize(), nullptr, &g.psScene));
    CHK(g.dev->CreatePixelShader(psX->GetBufferPointer(), psX->GetBufferSize(), nullptr, &g.psDiff));

    // the glass: --shader replaces the library's embedded HLSL, for tuning without rebuilding
    {
        std::string libSrc;
        if (!g.libShaderPath.empty())
        {
            libSrc = ReadTextFile(g.libShaderPath);
            if (libSrc.empty()) Fail("reading --shader file", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        }
        HRESULT ghr = g.glass.Initialize(g.dev.Get(), libSrc.empty() ? nullptr : libSrc.c_str());
        if (FAILED(ghr)) Fail("lg::Renderer::Initialize", ghr, g.glass.LastError());
    }
    // constant buffers
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = sizeof(FrameCB);
    CHK(g.dev->CreateBuffer(&bd, nullptr, &g.cbFrame));
    bd.ByteWidth = sizeof(RectCB);
    CHK(g.dev->CreateBuffer(&bd, nullptr, &g.cbPass));

    // states
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    CHK(g.dev->CreateSamplerState(&smp, &g.sLin));

    D3D11_QUERY_DESC oq{D3D11_QUERY_OCCLUSION, 0};
    CHK(g.dev->CreateQuery(&oq, &g.diffQuery));

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    CHK(g.dev->CreateRasterizerState(&rd, &g.rs));

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    CHK(g.dev->CreateDepthStencilState(&dd, &g.dsOff));

    g.timer = GpuTimer{};
    g.timer.init(g.dev.Get());

    // Direct2D / DirectWrite on the same device
    D2D1_FACTORY_OPTIONS fo{};
    if (!g.d2dFactory) // device-independent: survives a GPU switch (stroke styles and geometry belong to it)
        CHK(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)g.d2dFactory.GetAddressOf()));
    ComPtr<IDXGIDevice> dxgiDev0;
    CHK(g.dev.As(&dxgiDev0));
    ComPtr<ID2D1Device> d2dDev;
    CHK(g.d2dFactory->CreateDevice(dxgiDev0.Get(), &d2dDev));
    CHK(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g.d2d));
    g.d2d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    CHK(g.d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &g.brush));
    if (!g.dw) CHK(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g.dw.GetAddressOf()));
    if (!g.wic) CHK(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g.wic)));
}

// ------------------------------------------------------------------ desktop capture

// Copies the newest desktop image into the scene texture. Returns true if something other
// than this window changed. This window is excluded from capture (WDA_EXCLUDEFROMCAPTURE),
// so the glass never sees itself, but its own presents still show up as dirty rectangles.
static FILE* g_ddaLog = nullptr; // --ddalog: per-frame duplication metadata, for diagnosing redraw loops

// Counts, asynchronously, the pixels inside the glass rectangles where the newest desktop
// image (scene) differs from the image the glass is showing (sceneAlt).
static void IssueDiff()
{
    if (g.sceneIsShown || g.prevRects.empty()) return;
    if (g.diffPending)
    {
        g.diffAgain = true; // a newer image arrived before the answer: ask again afterwards
        return;
    }
    auto* c = g.ctx.Get();
    ID3D11ShaderResourceView* none[4] = {};
    c->PSSetShaderResources(0, 4, none);
    ID3D11RenderTargetView* rtv = g.comp.rtv.Get(); // scratch target: comp is refilled before every real use
    c->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0, 0, (float)g.vw, (float)g.vh, 0, 1};
    c->RSSetViewports(1, &vp);
    c->RSSetState(g.rs.Get());
    c->OMSetDepthStencilState(g.dsOff.Get(), 0);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff); // colour writes stay on so the pixel shader (and its discard) must run
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->VSSetShader(g.vsRect.Get(), nullptr, 0);
    c->PSSetShader(g.psDiff.Get(), nullptr, 0);
    ID3D11Buffer* cbs[2] = {g.cbFrame.Get(), g.cbPass.Get()};
    c->VSSetConstantBuffers(0, 2, cbs);
    c->PSSetConstantBuffers(0, 2, cbs);
    ID3D11ShaderResourceView* srvs[2] = {g.scene.srv.Get(), g.sceneAlt.srv.Get()};
    c->PSSetShaderResources(0, 2, srvs);
    c->Begin(g.diffQuery.Get());
    for (const RECT& r : g.prevRects)
    {
        RectCB cb{};
        cb.bounds[0] = (float)r.left; cb.bounds[1] = (float)r.top; cb.bounds[2] = (float)r.right; cb.bounds[3] = (float)r.bottom;
        c->UpdateSubresource(g.cbPass.Get(), 0, nullptr, &cb, 0, 0);
        c->Draw(4, 0);
    }
    c->End(g.diffQuery.Get());
    c->PSSetShaderResources(0, 4, none);
    c->OMSetRenderTargets(0, nullptr, nullptr);
    c->Flush();
    g.diffPending = true;
    g.diffsIssued++;
}

static void PollDiff()
{
    if (!g.diffPending) return;
    UINT64 changed = 0;
    if (g.ctx->GetData(g.diffQuery.Get(), &changed, sizeof changed, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
    g.diffPending = false;
    if (g_ddaLog) fprintf(g_ddaLog, "   diff result: %llu changed pixels\n", (unsigned long long)changed);
    const bool again = g.diffAgain;
    g.diffAgain = false;
    if (changed > 0)
    {
        g.diffsChanged++;
        // Several hits in a row mean the backdrop changes every frame (video, scrolling): stop
        // waiting for the test and draw every frame for a while. Slower changes are simply
        // redrawn one at a time.
        if (++g.changedRun >= 3) g.busyUntil = Now() + 0.35;
        g.sceneDirty = true;
        g.redraw = std::max(g.redraw, 1);
    }
    else
    {
        g.changedRun = 0;
        if (again) IssueDiff();
    }
}

static bool AcquireDesktop(UINT timeoutMs)
{
    if (!g.dupl)
    {
        double now = Now();
        if (now - g.duplRetryT < 0.5)
        {
            if (timeoutMs) Sleep(timeoutMs);
            return false;
        }
        g.duplRetryT = now;
        if (FAILED(g.output->DuplicateOutput(g.dev.Get(), &g.dupl))) return false;
    }
    DXGI_OUTDUPL_FRAME_INFO fi{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = g.dupl->AcquireNextFrame(timeoutMs, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
    if (FAILED(hr))
    {
        g.dupl.Reset(); // access lost (mode change, secure desktop...): recreate on a later call
        return false;
    }
    bool fresh = fi.LastPresentTime.QuadPart != 0 || !g.haveDesktop; // otherwise only the cursor moved
    bool render = false;
    if (fresh)
    {
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(res.As(&tex)))
        {
            // keep the image the glass is showing; the new one goes into the other texture
            if (g.sceneIsShown)
            {
                std::swap(g.scene, g.sceneAlt);
                g.sceneIsShown = false;
            }
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            D3D11_BOX box{0, 0, 0, std::min<UINT>(d.Width, (UINT)g.vw), std::min<UINT>(d.Height, (UINT)g.vh), 1};
            g.ctx->CopySubresourceRegion(g.scene.tex.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
            g.desktopFrames++;

            const bool echo = g.selfPending;
            g.selfPending = false;
            std::vector<BYTE> moves(fi.TotalMetadataBufferSize + 16), dirty(fi.TotalMetadataBufferSize + 16);
            UINT moveBytes = 0, dirtyBytes = 0;
            if (fi.TotalMetadataBufferSize > 0)
            {
                g.dupl->GetFrameMoveRects((UINT)moves.size(), (DXGI_OUTDUPL_MOVE_RECT*)moves.data(), &moveBytes);
                g.dupl->GetFrameDirtyRects((UINT)dirty.size(), (RECT*)dirty.data(), &dirtyBytes);
            }
            const RECT* dr = (const RECT*)dirty.data();
            const DXGI_OUTDUPL_MOVE_RECT* mr = (const DXGI_OUTDUPL_MOVE_RECT*)moves.data();
            const UINT nDirty = dirtyBytes / sizeof(RECT), nMove = moveBytes / sizeof(DXGI_OUTDUPL_MOVE_RECT);
            if (!g.haveDesktop || g.prevRects.empty())
                render = true;
            else if (!echo)
            {
                // No present of ours is mixed into this frame, so its dirty rectangles are
                // exact: redraw only if one of them reaches a piece of glass.
                auto hits = [&](const RECT& r)
                {
                    for (const RECT& q : g.prevRects)
                        if (r.left < q.right && r.right > q.left && r.top < q.bottom && r.bottom > q.top) return true;
                    return false;
                };
                render = (nDirty + nMove == 0);
                for (UINT i = 0; i < nDirty && !render; i++) render = hits(dr[i]);
                for (UINT i = 0; i < nMove && !render; i++) render = hits(mr[i].DestinationRect);
                if (!render) g.skippedFrames++;
            }
            else
            {
                // Our own present marked the whole window dirty. Ask the GPU whether anything
                // under the glass really changed; meanwhile keep drawing only if it recently did.
                g.echoFrames++;
                render = Now() < g.busyUntil;
                IssueDiff();
            }
            g.haveDesktop = true;
            if (render) g.sceneDirty = true;
            if (g_ddaLog)
            {
                fprintf(g_ddaLog, "t=%.4f accum=%u moves=%u dirty=%u echo=%d render=%d:", Now(), fi.AccumulatedFrames, nMove, nDirty, echo, render);
                for (UINT i = 0; i < nDirty && i < 6; i++)
                    fprintf(g_ddaLog, " [%ld,%ld %ldx%ld]", dr[i].left, dr[i].top, dr[i].right - dr[i].left, dr[i].bottom - dr[i].top);
                fprintf(g_ddaLog, "\n");
            }
        }
    }
    g.dupl->ReleaseFrame();
    return render;
}

// ------------------------------------------------------------------ text / content

static ComPtr<IDWriteTextFormat> Fmt(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                                     DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING,
                                     DWRITE_PARAGRAPH_ALIGNMENT pal = DWRITE_PARAGRAPH_ALIGNMENT_NEAR)
{
    ComPtr<IDWriteTextFormat> f;
    CHK(g.dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &f));
    f->SetTextAlignment(al);
    f->SetParagraphAlignment(pal);
    return f;
}

static void Text(const wchar_t* s, IDWriteTextFormat* f, float x, float y, float w, float h, D2D1_COLOR_F c)
{
    g.brush->SetColor(c);
    g.d2d->DrawText(s, (UINT32)wcslen(s), f, D2D1::RectF(x, y, x + w, y + h), g.brush.Get(),
                    D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

// White text with a soft dark halo (16 faint offset copies) so it stays readable on a bright wallpaper.
static void HaloText(const wchar_t* s, IDWriteTextFormat* f, float x, float y, float w, float h, float radius, float alpha)
{
    for (int ring = 1; ring <= 2; ring++)
        for (int i = 0; i < 8; i++)
        {
            float a = i * 0.7853982f + ring * 0.39f, r = radius * ring * 0.5f;
            Text(s, f, x + cosf(a) * r, y + sinf(a) * r + radius * 0.35f, w, h, D2D1::ColorF(0, 0.05f, 0.15f, alpha / ring));
        }
    Text(s, f, x, y, w, h, D2D1::ColorF(1, 1, 1, 1));
}

static void FillRR(float x, float y, float w, float h, float r, ID2D1Brush* b)
{
    g.d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), b);
}

static void FillRR(float x, float y, float w, float h, float r, D2D1_COLOR_F c)
{
    g.brush->SetColor(c);
    FillRR(x, y, w, h, r, g.brush.Get());
}

static ComPtr<ID2D1LinearGradientBrush> Grad(UINT32 c0, UINT32 c1, float x0, float y0, float x1, float y1)
{
    D2D1_GRADIENT_STOP st[2] = {{0.f, D2D1::ColorF(c0)}, {1.f, D2D1::ColorF(c1)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    CHK(g.d2d->CreateGradientStopCollection(st, 2, &sc));
    ComPtr<ID2D1LinearGradientBrush> b;
    CHK(g.d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1)), sc.Get(), &b));
    return b;
}

static D2D1_COLOR_F Hsv(float h, float s, float v)
{
    h -= floorf(h);
    int i = (int)floorf(h * 6);
    float f = h * 6 - i, p = v * (1 - s), q = v * (1 - f * s), t = v * (1 - (1 - f) * s);
    switch (i % 6)
    {
    case 0: return D2D1::ColorF(v, t, p);
    case 1: return D2D1::ColorF(q, v, p);
    case 2: return D2D1::ColorF(p, v, t);
    case 3: return D2D1::ColorF(p, q, v);
    case 4: return D2D1::ColorF(t, p, v);
    default: return D2D1::ColorF(v, p, q);
    }
}

static void InitText()
{
    // Segoe Fluent Icons ships with Windows 11; fall back to MDL2 on Windows 10.
    ComPtr<IDWriteFontCollection> fc;
    if (SUCCEEDED(g.dw->GetSystemFontCollection(&fc)))
    {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        fc->FindFamilyName(g.iconFont.c_str(), &idx, &exists);
        if (!exists) g.iconFont = L"Segoe MDL2 Assets";
    }
    const wchar_t* ui = L"Segoe UI Variable Text";
    g.fHud = Fmt(ui, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fIcon = Fmt(g.iconFont.c_str(), 19, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fAuto = Fmt(L"Segoe UI Variable Display", 17, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fTab = Fmt(ui, 11, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fCardTitle = Fmt(L"Segoe UI Variable Display", 17, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fLabel = Fmt(ui, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fValue = Fmt(ui, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                                    nullptr, 0, &g.roundStroke);
}

static ComPtr<ID2D1Bitmap1> TargetBitmap(ID3D11Texture2D* tex)
{
    ComPtr<IDXGISurface> surf;
    CHK(tex->QueryInterface(IID_PPV_ARGS(&surf)));
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * g.scale, 96 * g.scale);
    ComPtr<ID2D1Bitmap1> bmp;
    CHK(g.d2d->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmp));
    return bmp;
}

// The scrolling "page" behind the glass in window mode. Rendered once into a texture so
// that a frame never has to rasterise text.
static void BuildContent()
{
    const float CW = g.contentW, CH = g.contentH;
    int tw = (int)ceilf(CW * g.scale), th = std::min((int)ceilf(CH * g.scale), 16384);
    g.content = MakeRT(tw, th, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM);
    ComPtr<ID2D1Bitmap1> bmp = TargetBitmap(g.content.tex.Get());
    auto* dc = g.d2d.Get();
    dc->SetTarget(bmp.Get());
    dc->SetDpi(96 * g.scale, 96 * g.scale);
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));

    const wchar_t* disp = L"Segoe UI Variable Display";
    const wchar_t* body = L"Segoe UI Variable Text";
    const D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, 1);

    // --- hero
    auto fHero = Fmt(disp, 116, DWRITE_FONT_WEIGHT_BOLD);
    auto fSub = Fmt(disp, 30, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    auto fSmall = Fmt(body, 17, DWRITE_FONT_WEIGHT_NORMAL);
    HaloText(L"Liquid Glass", fHero.Get(), -4, 130, CW, 160, 5.0f, 0.045f);
    HaloText(L"กระจกเหลวบน Windows — หักเหแสงจริงแบบเรียลไทม์", fSub.Get(), 0, 280, CW, 50, 2.5f, 0.05f);
    Text(L"Direct3D 11  ·  Edge refraction  ·  Dual-Kawase blur  ·  SDF smooth-union", fSmall.Get(), 2, 338, CW, 30,
         D2D1::ColorF(1, 1, 1, 0.82f));

    // --- tile grids
    struct Tile { const wchar_t* emoji; const wchar_t* label; UINT32 c0, c1; };
    static const Tile tiles[15] = {
        {L"\U0001F30A", L"Ocean", 0x0A84FF, 0x64D2FF},   {L"\U0001F34A", L"Citrus", 0xFF9F0A, 0xFFD60A},
        {L"\U0001F338", L"Sakura", 0xFF375F, 0xFF9EBB},  {L"\U0001F340", L"Clover", 0x1FA84A, 0xA4F07A},
        {L"\U0001F525", L"Ember", 0xD70015, 0xFF9F0A},   {L"\U0001F3A7", L"Audio", 0x5E5CE6, 0xBF5AF2},
        {L"\U0001FA90", L"Saturn", 0x14143A, 0x5E5CE6},  {L"\U0001F349", L"Melon", 0xFF2D55, 0x34C759},
        {L"\U0001F98B", L"Morpho", 0x0040DD, 0x40C8E0},  {L"⚡", L"Volt", 0xFFD60A, 0xFF6B00},
        {L"\U0001F3A8", L"Palette", 0xFF6482, 0xFFB340}, {L"\U0001F680", L"Launch", 0x1C1C1E, 0x636366},
        {L"\U0001F308", L"Spectrum", 0x7D7AFF, 0x70D7FF},{L"\U0001F347", L"Grape", 0x8944AB, 0xDA8FFF},
        {L"\U0001F420", L"Reef", 0x00C7BE, 0x0A84FF},
    };
    auto fEmoji = Fmt(L"Segoe UI Emoji", 84, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    auto fTile = Fmt(body, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    auto drawTile = [&](const Tile& t, float x, float y)
    {
        auto gb = Grad(t.c0, t.c1, x, y, x + 192, y + 192);
        FillRR(x, y, 192, 192, 40, gb.Get());
        Text(t.emoji, fEmoji.Get(), x, y + 8, 192, 150, white);
        Text(t.label, fTile.Get(), x + 20, y + 158, 160, 24, D2D1::ColorF(1, 1, 1, 0.96f));
    };
    for (int i = 0; i < 10; i++)
        drawTile(tiles[i], (i % 5) * 212.f, 440.f + (i / 5) * 212.f);

    // --- text cards
    auto fHead = Fmt(disp, 27, DWRITE_FONT_WEIGHT_BOLD);
    auto fBody = Fmt(body, 15.5f, DWRITE_FONT_WEIGHT_NORMAL);
    fBody->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 25, 19);
    FillRR(0, 900, 510, 300, 36, D2D1::ColorF(1, 1, 1, 0.94f));
    Text(L"What makes it liquid?", fHead.Get(), 30, 926, 450, 40, D2D1::ColorF(0x111114));
    Text(L"Frosted acrylic only scatters light. This material bends it. Every pixel inside the bezel is pushed "
         L"inward along the edge normal, hardest at the rim, so the backdrop is mirrored and squeezed along "
         L"the edge like a thick lens. Shapes are signed distance fields, which lets two pieces of glass flow "
         L"into each other when they get close.",
         fBody.Get(), 30, 976, 450, 210, D2D1::ColorF(0x2C2C30));
    FillRR(530, 900, 510, 300, 36, D2D1::ColorF(0.06f, 0.06f, 0.08f, 0.90f));
    Text(L"ทำงานอย่างไร", fHead.Get(), 560, 926, 450, 40, white);
    Text(L"ฉากหลังถูกเรนเดอร์ลง texture ก่อน จากนั้น pixel shader คำนวณระยะจากขอบด้วย SDF "
         L"หาแนวตั้งฉากของผิวกระจก แล้วหักเหรังสีแยกสามช่วงคลื่น แดง เขียว น้ำเงิน "
         L"เพื่อให้เกิดขอบรุ้งแบบปริซึม ปิดท้ายด้วยแสงสะท้อนบางๆ ที่ขอบและเงาใต้กระจก",
         fBody.Get(), 560, 976, 450, 210, D2D1::ColorF(1, 1, 1, 0.88f));

    // --- stripes + checker (shows refraction clearly)
    {
        D2D1_RECT_F r = D2D1::RectF(0, 1260, CW, 1500);
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        CHK(g.d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, 36, 36), &geo));
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get()), nullptr);
        for (int i = 0; i < 52; i++)
        {
            g.brush->SetColor(Hsv(i / 26.f, 0.85f, 1.0f));
            dc->FillRectangle(D2D1::RectF(i * 20.f, 1260, i * 20.f + 20, 1400), g.brush.Get());
        }
        for (int y = 0; y < 5; y++)
            for (int x = 0; x < 52; x++)
            {
                g.brush->SetColor(((x + y) & 1) ? D2D1::ColorF(0x0B0B0D) : D2D1::ColorF(0xF5F5F7));
                dc->FillRectangle(D2D1::RectF(x * 20.f, 1400 + y * 20.f, x * 20.f + 20, 1420 + y * 20.f), g.brush.Get());
            }
        dc->PopLayer();
    }

    // --- big type
    auto fBig = Fmt(disp, 190, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    static const wchar_t* bigT[4] = {L"Aa", L"Bb", L"Cc", L"12"};
    static const UINT32 bigC[4] = {0xFF375F, 0xFFD60A, 0x30D158, 0x0A84FF};
    for (int i = 0; i < 4; i++)
        Text(bigT[i], fBig.Get(), i * 260.f, 1530, 260, 260, D2D1::ColorF(bigC[i]));

    // --- feature tiles
    struct Feat { const wchar_t* emoji; const wchar_t* head; const wchar_t* text; UINT32 c0, c1; };
    static const Feat feats[3] = {
        {L"\U0001F50D", L"Refraction", L"The rim shows a mirror image of whatever lies just inside it.", 0x0A84FF, 0x5E5CE6},
        {L"\U0001F48E", L"Dispersion", L"Red, green and blue each get their own index of refraction.", 0xBF5AF2, 0xFF375F},
        {L"✨", L"Specular", L"A thin rim light follows the surface normal around every shape.", 0xFF9F0A, 0xFF453A},
    };
    auto fFeatEmoji = Fmt(L"Segoe UI Emoji", 44, DWRITE_FONT_WEIGHT_NORMAL);
    auto fFeatHead = Fmt(disp, 25, DWRITE_FONT_WEIGHT_BOLD);
    auto fFeatBody = Fmt(body, 14.5f, DWRITE_FONT_WEIGHT_NORMAL);
    fFeatBody->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 22, 17);
    for (int i = 0; i < 3; i++)
    {
        float x = i * 353.3f, y = 1840;
        auto gb = Grad(feats[i].c0, feats[i].c1, x, y, x + 333, y + 230);
        FillRR(x, y, 333.3f, 230, 36, gb.Get());
        Text(feats[i].emoji, fFeatEmoji.Get(), x + 24, y + 22, 100, 64, white);
        Text(feats[i].head, fFeatHead.Get(), x + 26, y + 100, 290, 36, white);
        Text(feats[i].text, fFeatBody.Get(), x + 26, y + 140, 285, 80, D2D1::ColorF(1, 1, 1, 0.92f));
    }

    // --- concentric rings
    static const UINT32 ringC[4][2] = {{0xFF375F, 0xFFFFFF}, {0x0A84FF, 0x0B0B0D}, {0xFFD60A, 0x5E5CE6}, {0x30D158, 0xFFFFFF}};
    for (int i = 0; i < 4; i++)
    {
        float cx = 115 + i * 270.f, cy = 2245;
        for (int r = 0; r < 7; r++)
        {
            float rad = 115 - r * 16.f;
            g.brush->SetColor(D2D1::ColorF(ringC[i][r & 1]));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), g.brush.Get());
        }
    }

    // --- second tile row + footer
    for (int i = 0; i < 5; i++)
        drawTile(tiles[10 + i], i * 212.f, 2420);
    auto fFoot = Fmt(body, 16, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    Text(L"ลากเลนส์ไปชนแถบกระจกเพื่อดูการหลอมรวม  ·  เลื่อนด้วยล้อเมาส์หรือลากพื้นหลัง  ·  Space = หยุด/เล่น",
         fFoot.Get(), 0, 2660, CW, 30, D2D1::ColorF(1, 1, 1, 0.85f));

    CHK(dc->EndDraw());
    dc->SetTarget(nullptr);
}

static bool LoadWallpaper(const wchar_t* pathIn)
{
    const std::wstring keep = pathIn; // may point into g.wallPath itself
    const wchar_t* path = keep.c_str();
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(g.wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return false;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (!w || !h) return false;
    ComPtr<IWICBitmapSource> src = frame;
    const UINT maxDim = 3840;
    if (w > maxDim || h > maxDim)
    {
        float s = std::min((float)maxDim / w, (float)maxDim / h);
        UINT nw = std::max(1u, (UINT)(w * s)), nh = std::max(1u, (UINT)(h * s));
        ComPtr<IWICBitmapScaler> sc;
        if (SUCCEEDED(g.wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(src.Get(), nw, nh, WICBitmapInterpolationModeFant)))
        {
            src = sc;
            w = nw;
            h = nh;
        }
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(g.wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    std::vector<BYTE> px((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 0;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &tex))) return false;
    g.ctx->UpdateSubresource(tex.Get(), 0, nullptr, px.data(), w * 4, 0);
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(g.dev->CreateShaderResourceView(tex.Get(), nullptr, &srv))) return false;
    g.ctx->GenerateMips(srv.Get());
    g.wallSRV = srv;
    g.wallW = (int)w;
    g.wallPath = keep;
    g.wallH = (int)h;
    g.sceneDirty = true;
    return true;
}

// ------------------------------------------------------------------ layout

static float TabX(int i) { return g.rTab.x + kTabPad + kTabItem * (i + 0.5f); }

static void SliderTrack(int i, float& x0, float& x1, float& cy)
{
    x0 = g.rCard.x + 24;
    x1 = g.rCard.x + g.rCard.w - 24;
    cy = g.rCard.y + 56 + i * 56.f + 38;
}

static float SliderThumbX(int i)
{
    float x0, x1, cy;
    SliderTrack(i, x0, x1, cy);
    float t = (*SliderPtr(g.tgt, i) - kSliderLo[i]) / (kSliderHi[i] - kSliderLo[i]);
    return lerpf(x0, x1, clampv(t, 0.f, 1.f));
}

static void Layout()
{
    float W = g.vw / g.scale, H = g.vh / g.scale;
    RectF s = g.overlay ? g.safe : RectF{0, 0, W, H};
    g.rHud = {s.x + 20, s.y + 16, g.overlay ? 350.f : 276.f, 40};
    const float topW = TopCount() * 48.f + 8;
    g.rTop = {s.x + s.w - 20 - topW, s.y + 12, topW, 48};
    const bool play = !g.overlay && !g.plain;
    const float gap = 22; // room for the lens to hang over the bar's end without touching the round button
    float total = kTabW + (play ? gap + 64 : 0);
    float x0 = floorf(s.x + (s.w - total) * 0.5f);
    float by = s.y + s.h - 26 - kTabH;
    g.rTab = {x0, by, kTabW, kTabH};
    if (g.tabPosX >= 0)
    {
        float w = g.tabSizeW > 0 ? g.tabSizeW / g.scale : kTabW, h = g.tabSizeH > 0 ? g.tabSizeH / g.scale : kTabH;
        g.rTab = {g.tabPosX / g.scale - w * 0.5f, g.tabPosY / g.scale - h * 0.5f, w, h};
    }
    g.rPlay = {x0 + kTabW + gap, by, 64, 64};
    g.rCard = {s.x + s.w - 20 - 300, s.y + 132, 300, 346};
    if (!g.blobPlaced)
    {
        if (g.overlay)
        {
            g.blobX.snap(s.x + s.w * 0.5f - 330);
            g.blobY.snap(s.y + s.h * 0.45f);
        }
        else
        {
            // start on the headline so the lens has something to bend
            g.blobX.snap((W - g.contentW) * 0.5f + 392);
            g.blobY.snap(214);
        }
        g.blobPlaced = true;
    }
    g.blobX.target = clampv(g.blobX.target, 40.f, W - 40);
    g.blobY.target = clampv(g.blobY.target, 40.f, H - 40);
    if (g.drag != DragTab && !g.forceLens) g.lensX.target = TabX(g.tabSel);
}

static void Invalidate()
{
    g.uiDirty = true;
    g.redraw = std::max(g.redraw, 2);
}

static void CreateSizeResources()
{
    CHK(g.swap->GetBuffer(0, IID_PPV_ARGS(&g.backTex)));
    D3D11_TEXTURE2D_DESC bd;
    g.backTex->GetDesc(&bd);
    g.vw = (int)bd.Width;
    g.vh = (int)bd.Height;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    CHK(g.dev->CreateRenderTargetView(g.backTex.Get(), &rd, &g.backRTV));
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHK(g.dev->CreateRenderTargetView(g.backTex.Get(), &rd, &g.backRTVRaw));

    g.scene = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    if (g.overlay) g.sceneAlt = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    g.comp = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    g.bare = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    g.ui = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM);
    g.uiBmp = TargetBitmap(g.ui.tex.Get());
    g.uiSel = MakeRT(g.vw, g.vh, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM);
    g.uiSelBmp = TargetBitmap(g.uiSel.tex.Get());
    // CPU-readable copy of the most blurred level of the library's blur chain, for the
    // backdrop luminance probe (each level halves the size, all are R8G8B8A8_UNORM_SRGB)
    g.probeW = std::max(1, g.vw >> lg::Renderer::Levels());
    g.probeH = std::max(1, g.vh >> lg::Renderer::Levels());
    D3D11_TEXTURE2D_DESC pd{};
    pd.Width = g.probeW;
    pd.Height = g.probeH;
    pd.MipLevels = 1;
    pd.ArraySize = 1;
    pd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    pd.SampleDesc.Count = 1;
    pd.Usage = D3D11_USAGE_STAGING;
    pd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g.probeTex.Reset();
    CHK(g.dev->CreateTexture2D(&pd, nullptr, &g.probeTex));
    g.probeState = 0;
    g.sceneDirty = true;
    g.haveDesktop = false;
    g.sceneIsShown = false;

    Layout();
    if (!g.forceLens) g.lensX.snap(TabX(g.tabSel));
    g.maskDirty = true;
    Invalidate();
}

static void Resize(int w, int h)
{
    if (!g.swap || g.overlay || w <= 0 || h <= 0 || (w == g.vw && h == g.vh)) return;
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g.d2d->SetTarget(nullptr);
    g.uiBmp.Reset();
    g.uiSelBmp.Reset();
    g.backRTV.Reset();
    g.backRTVRaw.Reset();
    g.backTex.Reset();
    g.ctx->ClearState();
    g.ctx->Flush();
    CHK(g.swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT));
    CreateSizeResources();
}

// ------------------------------------------------------------------ GPU switch

static std::wstring ShortGpuName()
{
    std::wstring s = g.adapterName;
    for (const wchar_t* cut : {L"(R)", L"(TM)", L"NVIDIA ", L"GeForce ", L"Intel ", L"AMD ", L" Graphics", L" Laptop GPU"})
        for (size_t p; (p = s.find(cut)) != std::wstring::npos;) s.erase(p, wcslen(cut));
    return s;
}

static void UpdateTitle()
{
    if (g.overlay) return;
    std::wstring title = L"Liquid Glass — " + g.adapterName +
                         L" — drag the lens · scroll · Space pause · D appearance · B background · G switch GPU · H panel · O desktop mode · 1-5 presets · V iOS 26/27 look · R refraction model";
    SetWindowTextW(g.hwnd, title.c_str());
}

// Releases everything that lives on the current GPU. The Direct2D, DirectWrite and WIC
// factories, the text formats and all of the app's own state stay.
static void DestroyDevice()
{
    if (g.d2d) g.d2d->SetTarget(nullptr);
    g.uiBmp.Reset(); g.uiSelBmp.Reset(); g.brush.Reset(); g.d2d.Reset();
    g.backRTV.Reset(); g.backRTVRaw.Reset(); g.backTex.Reset();
    g.scene = RT{}; g.sceneAlt = RT{}; g.comp = RT{}; g.bare = RT{}; g.ui = RT{}; g.uiSel = RT{}; g.content = RT{};
    g.glass.Shutdown();
    g.wallSRV.Reset(); g.probeTex.Reset();
    g.vsFull.Reset(); g.vsRect.Reset();
    g.psScene.Reset(); g.psDiff.Reset();
    g.cbFrame.Reset(); g.cbPass.Reset(); g.sLin.Reset();
    g.bsNoWrite.Reset(); g.rs.Reset(); g.dsOff.Reset();
    g.diffQuery.Reset();
    g.timer = GpuTimer{};
    g.dupl.Reset(); g.output.Reset();
    g.dcompVisual.Reset(); g.dcompTarget.Reset(); g.dcomp.Reset();
    if (g.waitable)
    {
        CloseHandle(g.waitable);
        g.waitable = nullptr;
    }
    g.swap.Reset();
    if (g.ctx)
    {
        g.ctx->ClearState(); // a window can only hold one flip-model swap chain, so the old
        g.ctx->Flush();      // one has to be really gone before the next is created
    }
    g.ctx.Reset();
    g.dev.Reset();
    g.vw = g.vh = 0;
}

// Moves the whole renderer to the other GPU without closing the window: the device and
// everything on it is rebuilt, while scroll position, lens, presets and springs carry on.
static void SwitchGpu()
{
    if (g.overlay || g.gpuCount < 2) return;
    g.highPerf = !g.highPerf;
    DestroyDevice();
    CreateDevice(g.highPerf, g.debugLayer, g.shaderPath);
    BuildContent();
    if (!g.wallPath.empty()) LoadWallpaper(g.wallPath.c_str());
    CreateSizeResources();
    UpdateTitle();
    g.firstPresent = true;
    g.fps = 0;
    g.gpuMs = 0;
    g.fpsFrames = 0;
    g.lastT = g.fpsT0 = Now();
    Invalidate();
}

// ------------------------------------------------------------------ UI layer (Direct2D)

// Label colour for an element: white on dark glass, near-black on light glass.
static D2D1_COLOR_F Ink(int el, float a)
{
    float p = clampv(g.pol[el].x * 0.5f + 0.5f, 0.f, 1.f);
    return D2D1::ColorF(p, p, p, a * lerpf(0.88f, 1.f, p));
}

// System blue: #007AFF on light glass, #0A84FF on dark glass.
static D2D1_COLOR_F Accent(int el, float a = 1.f)
{
    float p = clampv(g.pol[el].x * 0.5f + 0.5f, 0.f, 1.f);
    return D2D1::ColorF(lerpf(0.0f, 0.039f, p), lerpf(0.478f, 0.518f, p), 1.0f, a);
}

// Solid tab glyphs, drawn as geometry so they read like filled system symbols.
static void DrawTabIcon(int i, float cx, float cy, float r, D2D1_COLOR_F c)
{
    auto* dc = g.d2d.Get();
    g.brush->SetColor(c);
    auto* b = g.brush.Get();
    auto P = [&](float x, float y) { return D2D1::Point2F(cx + x * r, cy + y * r); };
    auto path = [&](ComPtr<ID2D1PathGeometry>& geo, ComPtr<ID2D1GeometrySink>& sink)
    {
        CHK(g.d2dFactory->CreatePathGeometry(&geo));
        CHK(geo->Open(&sink));
    };
    switch (i)
    {
    case 0: // Regular: a drop
    {
        ComPtr<ID2D1PathGeometry> geo;
        ComPtr<ID2D1GeometrySink> sink;
        path(geo, sink);
        sink->BeginFigure(P(0, -1.0f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddBezier(D2D1::BezierSegment(P(0.20f, -0.62f), P(0.72f, -0.20f), P(0.72f, 0.30f)));
        sink->AddArc(D2D1::ArcSegment(P(-0.72f, 0.30f), D2D1::SizeF(0.72f * r, 0.72f * r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->AddBezier(D2D1::BezierSegment(P(-0.72f, -0.20f), P(-0.20f, -0.62f), P(0, -1.0f)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(geo.Get(), b);
        break;
    }
    case 1: // Clear: a lens
        dc->DrawEllipse(D2D1::Ellipse(P(0, 0), 0.80f * r, 0.80f * r), b, 0.27f * r);
        dc->FillEllipse(D2D1::Ellipse(P(0, 0), 0.30f * r, 0.30f * r), b);
        break;
    case 2: // Tinted: a half-filled disc
    {
        dc->DrawEllipse(D2D1::Ellipse(P(0, 0), 0.82f * r, 0.82f * r), b, 0.22f * r);
        ComPtr<ID2D1PathGeometry> geo;
        ComPtr<ID2D1GeometrySink> sink;
        path(geo, sink);
        sink->BeginFigure(P(0, -0.82f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddArc(D2D1::ArcSegment(P(0, 0.82f), D2D1::SizeF(0.82f * r, 0.82f * r), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(geo.Get(), b);
        break;
    }
    case 3: // Prism: a rounded triangle
    {
        ComPtr<ID2D1PathGeometry> geo;
        ComPtr<ID2D1GeometrySink> sink;
        path(geo, sink);
        sink->BeginFigure(P(0, -0.80f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(P(0.84f, 0.66f));
        sink->AddLine(P(-0.84f, 0.66f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(geo.Get(), b);
        dc->DrawGeometry(geo.Get(), b, 0.26f * r, g.roundStroke.Get());
        break;
    }
    default: // Frosted: a snowflake
        for (int k = 0; k < 3; k++)
        {
            float a = 1.5707963f + k * 1.0471976f;
            dc->DrawLine(P(cosf(a) * 0.92f, sinf(a) * 0.92f), P(-cosf(a) * 0.92f, -sinf(a) * 0.92f), b, 0.26f * r, g.roundStroke.Get());
        }
        break;
    }
}

// measured: icon centre 23.8 pt and label centre 45.3 pt below the top of a 62 pt bar
static const float kTabIconY = 26, kTabIconR = 14, kTabLabelY = 41.5f;

// A little chip, for the GPU switch.
static void DrawChipIcon(float cx, float cy, float r, D2D1_COLOR_F c)
{
    auto* dc = g.d2d.Get();
    g.brush->SetColor(c);
    auto* b = g.brush.Get();
    const float body = 0.64f * r, pin = 1.0f * r, w = 1.5f;
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - body, cy - body, cx + body, cy + body), 0.2f * r, 0.2f * r), b, w);
    dc->FillRectangle(D2D1::RectF(cx - 0.28f * r, cy - 0.28f * r, cx + 0.28f * r, cy + 0.28f * r), b);
    for (int k = -1; k <= 1; k++)
    {
        float o = k * 0.40f * r;
        dc->DrawLine(D2D1::Point2F(cx + o, cy - body), D2D1::Point2F(cx + o, cy - pin), b, w);
        dc->DrawLine(D2D1::Point2F(cx + o, cy + body), D2D1::Point2F(cx + o, cy + pin), b, w);
        dc->DrawLine(D2D1::Point2F(cx - body, cy + o), D2D1::Point2F(cx - pin, cy + o), b, w);
        dc->DrawLine(D2D1::Point2F(cx + body, cy + o), D2D1::Point2F(cx + pin, cy + o), b, w);
    }
}
static void DrawUI()
{
    auto* dc = g.d2d.Get();
    dc->SetTarget(g.uiBmp.Get());
    dc->SetDpi(96 * g.scale, 96 * g.scale);
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));

    // HUD
    wchar_t hud[160];
    if (g.overlay)
    {
        if (g.idleShown) swprintf(hud, 160, L"idle  ·  desktop unchanged  ·  Ctrl+Alt+G = exit");
        else swprintf(hud, 160, L"%.0f fps  ·  GPU %.2f ms  ·  Ctrl+Alt+G = exit", g.fps, g.gpuMs);
    }
    else if (g.idleShown)
        swprintf(hud, 160, L"idle  ·  no redraw  ·  %ls", ShortGpuName().c_str());
    else
        swprintf(hud, 160, L"%.0f fps  ·  %.2f ms  ·  %ls", g.fps, g.gpuMs, ShortGpuName().c_str());
    if (g.look == 1 || g.snell)
        wcscat_s(hud, 160, g.look == 1 && g.snell ? L"  ·  iOS 26 · Snell" : g.look == 1 ? L"  ·  iOS 26 look" : L"  ·  Snell");
    Text(hud, g.fHud.Get(), g.rHud.x, g.rHud.y, g.rHud.w, g.rHud.h, Ink(ElHud, 0.95f));

    // top buttons
    for (int i = 0, nTop = TopCount(); i < nTop; i++)
    {
        float cx = g.rTop.x + 4 + 24 + 48.f * i, cy = g.rTop.cy();
        Act act = TopAct(i);
        // lit while the panel is open, and while the discrete GPU is the one in use
        bool hov = g.hoverBtn == i, prs = g.pressedBtn == i, on = (act == ActPanel && g.panelOn) || (act == ActGpu && g.highPerf);
        if (hov || prs || on)
        {
            g.brush->SetColor(Ink(ElTop, prs ? 0.24f : hov ? 0.13f : 0.16f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 20, 20), g.brush.Get());
        }
        const wchar_t* glyph = L"";
        switch (act)
        {
        case ActAppearance: glyph = g.appearance == 1 ? L"" : L""; break;
        case ActBackground: glyph = L""; break;
        case ActDesktop: glyph = L""; break;
        case ActWindow: glyph = L""; break;
        case ActPanel: glyph = L""; break;
        case ActClose: glyph = L""; break;
        default: break;
        }
        if (act == ActGpu)
            DrawChipIcon(cx, cy, 9.5f, Ink(ElTop, 0.95f));
        else if (act == ActAppearance && g.appearance == 0)
            Text(L"A", g.fAuto.Get(), cx - 24, cy - 25, 48, 48, Ink(ElTop, 0.95f));
        else
            Text(glyph, g.fIcon.Get(), cx - 24, cy - 24, 48, 48, Ink(ElTop, 0.95f));
    }

    // tab bar: a darker platter sits behind the selected item, which is drawn in the accent
    // colour. While the lens is up, the platter is gone and the lens does the colouring.
    float amt = clampv(g.lensAmt.x, 0.f, 1.f);
    float tp = clampv(g.pol[ElTab].x * 0.5f + 0.5f, 0.f, 1.f);
    if (g.tabContent) FillRR(g.lensX.x - 41.5f, g.rTab.y + 3, 83, g.rTab.h - 6, (g.rTab.h - 6) * 0.5f, D2D1::ColorF(0, 0, 0, lerpf(0.08f, 0.42f, tp) * (1 - amt)));
    D2D1_COLOR_F idle = Ink(ElTab, lerpf(0.60f, 0.50f, tp)), blue = Accent(ElTab);
    {
        // on accent-tinted glass the selected item is white, as blue on blue would vanish
        float ac = clampv(g.cur.accent, 0.f, 1.f);
        blue.r = lerpf(blue.r, 1.f, ac); blue.g = lerpf(blue.g, 1.f, ac); blue.b = lerpf(blue.b, 1.f, ac);
    }
    for (int i = 0; i < (g.tabContent ? kTabN : 0); i++)
    {
        float cx = TabX(i);
        float sel = (1 - amt) * clampv(1.3f - fabsf(g.lensX.x - cx) / (kTabItem * 0.5f), 0.f, 1.f);
        D2D1_COLOR_F c = D2D1::ColorF(lerpf(idle.r, blue.r, sel), lerpf(idle.g, blue.g, sel), lerpf(idle.b, blue.b, sel), lerpf(idle.a, 1.f, sel));
        DrawTabIcon(i, cx, g.rTab.y + kTabIconY, kTabIconR, c);
        Text(kTabNames[i], g.fTab.Get(), cx - kTabItem * 0.5f, g.rTab.y + kTabLabelY, kTabItem, 16, c);
    }

    // play / pause (window mode only)
    if (!g.overlay && !g.plain)
    {
        if (g.hoverBtn == kPlayBtn || g.pressedBtn == kPlayBtn)
        {
            g.brush->SetColor(Ink(ElPlay, g.pressedBtn == kPlayBtn ? 0.22f : 0.11f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(g.rPlay.cx(), g.rPlay.cy()), 26, 26), g.brush.Get());
        }
        Text(g.playing ? L"" : L"", g.fIcon.Get(), g.rPlay.x, g.rPlay.y, g.rPlay.w, g.rPlay.h, Ink(ElPlay, 0.95f));
    }

    // control card
    float ca = smooth(0.78f, 1.0f, g.cardT.x);
    if (ca > 0.01f)
    {
        Text(L"Glass material", g.fCardTitle.Get(), g.rCard.x + 24, g.rCard.y + 14, 200, 32, Ink(ElCard, 0.97f * ca));
        float sl = clampv(g.sLensAmt.x, 0.f, 1.f);
        for (int i = 0; i < 5; i++)
        {
            float x0, x1, cy;
            SliderTrack(i, x0, x1, cy);
            float top = g.rCard.y + 56 + i * 56.f;
            wchar_t val[32];
            float v = *SliderPtr(g.tgt, i);
            if (i == 1) swprintf(val, 32, L"%.0f px", v);
            else swprintf(val, 32, L"%.2f", v);
            Text(kSliderName[i], g.fLabel.Get(), x0, top + 2, 160, 22, Ink(ElCard, 0.88f * ca));
            Text(val, g.fValue.Get(), x1 - 100, top + 2, 100, 22, Ink(ElCard, 0.75f * ca));
            float tx = SliderThumbX(i);
            FillRR(x0, cy - 3, x1 - x0, 6, 3, Ink(ElCard, 0.20f * ca));
            FillRR(x0, cy - 3, std::max(tx - x0, 6.f), 6, 3, Accent(ElCard, ca));
            float ta = ca * ((g.drag == DragSlider || g.forceSLens) && g.sliderIdx == i ? 1 - sl : 1.f);
            FillRR(tx - 17, cy - 11, 34, 22, 11, D2D1::ColorF(0, 0, 0, 0.18f * ta));
            FillRR(tx - 16, cy - 10, 32, 20, 10, D2D1::ColorF(1, 1, 1, ta));
        }
    }

    CHK(dc->EndDraw());

    // Coverage mask of the tab icons and labels. The selection lens draws it on top of what
    // it refracts (magnified a little, never bent) in the accent colour. It only depends on
    // the layout, so it is redrawn on resize, not with every UI change.
    if (!g.maskDirty)
    {
        dc->SetTarget(nullptr);
        return;
    }
    g.maskDirty = false;
    dc->SetTarget(g.uiSelBmp.Get());
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    for (int i = 0; i < (g.tabContent ? kTabN : 0); i++)
    {
        DrawTabIcon(i, TabX(i), g.rTab.y + kTabIconY, kTabIconR, D2D1::ColorF(1, 1, 1, 1));
        Text(kTabNames[i], g.fTab.Get(), TabX(i) - kTabItem * 0.5f, g.rTab.y + kTabLabelY, kTabItem, 16, D2D1::ColorF(1, 1, 1, 1));
    }
    CHK(dc->EndDraw());
    dc->SetTarget(nullptr);
}

// ------------------------------------------------------------------ simulation

static void ApplyPreset(int i)
{
    g.tabSel = clampv(i, 0, kTabN - 1);
    g.tgt = kPresets[g.tabSel];
    Invalidate();
}

static bool ParamsActive()
{
    return fabsf(g.cur.refr - g.tgt.refr) > 0.002f || fabsf(g.cur.bezel - g.tgt.bezel) > 0.02f ||
           fabsf(g.cur.frost - g.tgt.frost) > 0.002f || fabsf(g.cur.disp - g.tgt.disp) > 0.0005f ||
           fabsf(g.cur.tint - g.tgt.tint) > 0.002f || fabsf(g.cur.accent - g.tgt.accent) > 0.002f;
}

static bool SpringsActive()
{
    if (g.blobX.active() || g.blobY.active() || g.lensX.active() || g.lensAmt.active() || g.sLensAmt.active() || g.cardT.active())
        return true;
    for (auto& p : g.press)
        if (p.active()) return true;
    for (auto& p : g.pol)
        if (p.active()) return true;
    return false;
}

static float MaxScroll() { return std::max(0.f, g.contentH - g.vh / g.scale); }

static bool Animating()
{
    return g.playing || g.drag != DragNone || fabsf(g.scrollTarget - g.scrollPos) > 0.05f || SpringsActive() || ParamsActive() ||
           fabsf(g.lx - g.lxT) > 0.003f || fabsf(g.ly - g.lyT) > 0.003f;
}

static void Update(float dt)
{
    if (g.playing) g.time += dt;

    float a = 1 - expf(-dt * 9);
    g.cur.refr += (g.tgt.refr - g.cur.refr) * a;
    g.cur.bezel += (g.tgt.bezel - g.cur.bezel) * a;
    g.cur.frost += (g.tgt.frost - g.cur.frost) * a;
    g.cur.disp += (g.tgt.disp - g.cur.disp) * a;
    g.cur.tint += (g.tgt.tint - g.cur.tint) * a;
    g.cur.accent += (g.tgt.accent - g.cur.accent) * a;

    float la = 1 - expf(-dt * 7);
    g.lx += (g.lxT - g.lx) * la;
    g.ly += (g.lyT - g.ly) * la;

    if (!g.overlay)
    {
        float maxS = MaxScroll(), before = g.scrollPos;
        if (g.playing && g.drag != DragScroll && g.time > 1.5f)
        {
            g.scrollTarget += g.autoDir * 30 * dt;
            if (g.scrollTarget >= maxS) g.autoDir = -1;
            if (g.scrollTarget <= 0) g.autoDir = 1;
        }
        g.scrollTarget = clampv(g.scrollTarget, 0.f, maxS);
        if (g.drag == DragScroll) g.scrollPos = g.scrollTarget;
        else g.scrollPos += (g.scrollTarget - g.scrollPos) * (1 - expf(-dt * 14));
        if (fabsf(g.scrollPos - before) > 0.01f) g.sceneDirty = true;
        if (g.playing && (g.bgMode == 1 || !g.wallSRV)) g.sceneDirty = true;
    }

    // light / dark appearance per element: forced, or chosen from what is behind it
    if (g.appearance == 0 && g.probeValid && !g.polSnapped)
    {
        for (int i = 0; i < ElCount; i++) g.pol[i].snap(g.luma[i] > 0.53f ? -1.f : 1.f);
        g.polSnapped = true;
        g.uiDirty = true;
    }
    for (int i = 0; i < ElCount; i++)
    {
        float t = g.pol[i].target;
        if (g.appearance == 1) t = 1;
        else if (g.appearance == 2) t = -1;
        else if (g.probeValid)
        {
            if (t > 0 && g.luma[i] > 0.60f) t = -1;       // backdrop got bright: light glass, dark labels
            else if (t < 0 && g.luma[i] < 0.46f) t = 1;   // backdrop got dark: dark glass, light labels
        }
        g.pol[i].target = t;
    }

    int sub = std::max(1, (int)ceilf(dt * 240));
    float h = dt / sub;
    bool polActive = false;
    for (int i = 0; i < sub; i++)
    {
        g.blobX.step(h);
        g.blobY.step(h);
        g.lensX.step(h);
        g.lensAmt.step(h);
        g.sLensAmt.step(h);
        g.cardT.step(h);
        for (auto& p : g.press) p.step(h);
        for (auto& p : g.pol) p.step(h);
    }
    for (auto& p : g.pol) polActive = polActive || p.active();
    if (g.lensX.active() || g.lensAmt.active() || g.sLensAmt.active() || g.cardT.active() || polActive) g.uiDirty = true;
}

// ------------------------------------------------------------------ render

static void Pass(ID3D11RenderTargetView* rtv, int w, int h, ID3D11PixelShader* ps, ID3D11ShaderResourceView* s0,
                 ID3D11ShaderResourceView* s1 = nullptr, ID3D11ShaderResourceView* s2 = nullptr, ID3D11ShaderResourceView* s3 = nullptr)
{
    ID3D11ShaderResourceView* none[4] = {};
    g.ctx->PSSetShaderResources(0, 4, none);
    g.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    g.ctx->RSSetViewports(1, &vp);
    g.ctx->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srvs[4] = {s0, s1, s2, s3};
    g.ctx->PSSetShaderResources(0, 4, srvs);
}
// The demo lays its shapes out in DIPs; the library works in pixels.
static lg::Shape ToLg(const Shape& sh)
{
    const float s = g.scale;
    lg::Shape o;
    o.x = sh.cx * s; o.y = sh.cy * s; o.halfWidth = sh.hx * s; o.halfHeight = sh.hy * s;
    o.radius = sh.radius * s; o.cornerExponent = sh.n; o.merge = sh.k * s;
    o.frost = sh.frost; o.tint = sh.tint; o.refraction = sh.refr; o.magnify = sh.lens; o.press = sh.press;
    o.bezel = (sh.bezelAbs > 0 ? sh.bezelAbs : g.cur.bezel * sh.bezelMul) * s;
    o.polarity = sh.pol; o.rim = sh.rim; o.dispersion = sh.dispAdd;
    return o;
}

static lg::Material GlassMaterial()
{
    lg::Material m = lg::MaterialFor(g.look == 1 ? lg::Look::Ios26 : lg::Look::Ios27);
    m.refractionModel = g.snell ? lg::Refraction::Snell : lg::Refraction::Profile;
    m.ior = g.ior;
    m.thickness = g.thickness;
    m.refraction = 2.0f * g.cur.refr;
    m.falloff = g.falloff;
    m.dispersion = g.cur.disp;
    m.bezel = g.cur.bezel * g.scale;
    m.tint = g.cur.tint;
    m.saturation = g.satOverride >= 0 ? g.satOverride : 1.35f;
    if (g.edgeOverride >= 0) m.edgeDarkening = g.edgeOverride;
    if (g.specOverride >= 0) m.specular = g.specOverride;
    if (g.darkTintOverride >= 0) { m.darkTint[0] = m.darkTint[1] = g.darkTintOverride; m.darkTint[2] = g.darkTintOverride + 0.008f; }
    m.shadow = 0.30f;
    m.accent[0] = 0.0f; m.accent[1] = 0.19f; m.accent[2] = 1.0f; m.accent[3] = clampv(g.cur.accent, 0.f, 1.f);
    // ink for icons seen through a lens (linear): #0A84FF on dark glass, #007AFF on light, white on tinted glass
    float tp = clampv(g.pol[ElTab].x * 0.5f + 0.5f, 0.f, 1.f), ac = clampv(g.cur.accent, 0.f, 1.f);
    m.ink[0] = lerpf(lerpf(0.0f, 0.0030f, tp), 1.f, ac); m.ink[1] = lerpf(lerpf(0.194f, 0.231f, tp), 1.f, ac); m.ink[2] = 1.0f;
    // highlights on the top and bottom edges, as measured; they swing a little with the pointer,
    // like tilting a phone
    float lx = g.lx * 0.9f, ly = -0.85f + g.ly * 0.35f, ll = sqrtf(lx * lx + ly * ly);
    m.lightDir[0] = lx / ll; m.lightDir[1] = ly / ll;
    m.pointer[0] = g.mx * g.scale; m.pointer[1] = g.my * g.scale;
    return m;
}
// The frost of the current preset, adjusted for the selected look (iOS 26 diffuses less).
static float LookFrost()
{
    return lg::FrostFor(g.look == 1 ? lg::Look::Ios26 : lg::Look::Ios27, clampv(g.cur.frost, 0.f, 1.f));
}

static void BuildBaseShapes(std::vector<Shape>& out)
{
    const float frost = LookFrost();
    auto add = [&](const RectF& r, float radius, float n, float k, float fr, float tint, float press, float growX, float growY, float pol)
    {
        Shape s{};
        s.cx = r.cx(); s.cy = r.cy(); s.hx = r.w * 0.5f + growX * press; s.hy = r.h * 0.5f + growY * press;
        s.radius = radius + growY * press; s.n = n; s.k = k;
        s.frost = fr; s.tint = tint; s.refr = 1; s.lens = 0; s.press = press;
        s.bezelMul = 1; s.pol = pol; s.rim = g.barRim; // the edge light on system chrome is faint
        out.push_back(s);
    };
    // static chrome: tiny k so neighbours stay separate
    if (!g.plain)
    {
        add(g.rHud, g.rHud.h * 0.5f, 2, 6, frost, 1, 0, 0, 0, g.pol[ElHud].x);
        add(g.rTop, g.rTop.h * 0.5f, 2, 6, frost, 1, clampv(g.press[1].x, 0.f, 1.5f), 2.5f, 2.5f, g.pol[ElTop].x);
    }
    // the tab bar swells when it is touched, a little more sideways than up and down
    add(g.rTab, g.rTab.h * 0.5f, 2, 6, frost, 1, clampv(g.press[2].x, 0.f, 1.3f), 7, 3, g.pol[ElTab].x);
    if (g.plain) return;
    if (!g.overlay) add(g.rPlay, g.rPlay.h * 0.5f, 2, 6, frost, 1, clampv(g.press[3].x, 0.f, 1.5f), 2.5f, 2.5f, g.pol[ElPlay].x);

    // control card: grows out of the settings button like a droplet
    float T = g.cardT.x;
    if (T > 0.02f)
    {
        RectF b{g.rTop.x + 4 + 48.f * PanelButtonIndex() + 4, g.rTop.y + 4, 40, 40};
        RectF r{lerpf(b.x, g.rCard.x, T), lerpf(b.y, g.rCard.y, T), lerpf(b.w, g.rCard.w, T), lerpf(b.h, g.rCard.h, T)};
        float tc = clampv(T, 0.f, 1.f);
        add(r, lerpf(20, 44, tc), lerpf(2.0f, 3.0f, tc), 40, std::min(1.f, frost + 0.15f * tc), 1.1f, 0, 0, 0,
            lerpf(g.pol[ElTop].x, g.pol[ElCard].x, tc));
    }

    // free lens: clear thick glass, stretches along its velocity, merges with anything it touches
    {
        float sx = clampv(fabsf(g.blobX.v) / 3800.f, 0.f, 0.32f), sy = clampv(fabsf(g.blobY.v) / 3800.f, 0.f, 0.32f);
        float pr = clampv(g.press[4].x, -0.5f, 1.5f);
        float R = 74 * (1 + 0.07f * pr);
        Shape s{};
        s.cx = g.blobX.x; s.cy = g.blobY.x;
        s.hx = R * (1 + sx - 0.55f * sy); s.hy = R * (1 + sy - 0.55f * sx);
        s.radius = std::min(s.hx, s.hy); s.n = 2; s.k = 44;
        s.frost = 0; s.tint = 0.10f; s.refr = 1.0f; s.lens = 0.0f; s.press = clampv(pr, 0.f, 1.5f);
        s.bezelMul = 2.2f; s.pol = 1; s.rim = 0.6f; s.dispAdd = 0.03f;
        out.push_back(s);
    }
}
// Average perceptual brightness (0..1) of the blurred backdrop behind a rectangle.
static float RectLuma(const BYTE* data, UINT pitch, const RectF& r)
{
    float sx = g.scale * g.probeW / g.vw, sy = g.scale * g.probeH / g.vh;
    int x0 = clampv((int)floorf((r.x + 4) * sx), 0, g.probeW - 1), x1 = clampv((int)ceilf((r.x + r.w - 4) * sx), x0 + 1, g.probeW);
    int y0 = clampv((int)floorf((r.y + 4) * sy), 0, g.probeH - 1), y1 = clampv((int)ceilf((r.y + r.h - 4) * sy), y0 + 1, g.probeH);
    double sum = 0;
    for (int y = y0; y < y1; y++)
    {
        const BYTE* row = data + (size_t)y * pitch + (size_t)x0 * 4;
        for (int x = x0; x < x1; x++, row += 4) sum += 0.2126 * row[0] + 0.7152 * row[1] + 0.0722 * row[2];
    }
    return (float)(sum / (255.0 * (x1 - x0) * (y1 - y0)));
}

// The backdrop probe: a copy of the most blurred level is read back a few frames late (it
// never stalls the GPU) and tells each element whether it sits on something light or dark.
static bool ProbeActive() { return g.appearance == 0 && g.probeTex; }

// True when a frame should be drawn just so the newest backdrop gets measured.
static bool ProbeWantsFrame()
{
    if (!ProbeActive()) return false;
    if (g.probeState == 1) return !g.overlay; // window mode has no idle loop to poll from
    return g.sceneDirty && Now() - g.probeT >= 0.08;
}

static void ProbePoll()
{
    if (!ProbeActive() || g.probeState != 1) return;
    D3D11_MAPPED_SUBRESOURCE m;
    if (g.ctx->Map(g.probeTex.Get(), 0, D3D11_MAP_READ, g.probeBlocking ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) return;
    const RectF* rects[ElCount] = {&g.rHud, &g.rTop, &g.rTab, &g.rPlay, &g.rCard};
    bool flips = !g.polSnapped;
    for (int i = 0; i < ElCount; i++)
    {
        g.luma[i] = RectLuma((const BYTE*)m.pData, m.RowPitch, *rects[i]);
        float t = g.pol[i].target;
        flips = flips || (t > 0 && g.luma[i] > 0.60f) || (t < 0 && g.luma[i] < 0.46f);
    }
    g.ctx->Unmap(g.probeTex.Get(), 0);
    g.probeState = 0;
    g.probeValid = true;
    if (flips) g.redraw = std::max(g.redraw, 1); // an element is about to change appearance
}

static void ProbeIssue(ID3D11DeviceContext* c)
{
    if (!ProbeActive() || g.probeState != 0 || !g.sceneDirty) return;
    if (!g.probeBlocking && Now() - g.probeT < 0.08) return; // a dozen measurements a second is plenty
    c->CopyResource(g.probeTex.Get(), g.glass.BlurLevel(lg::Renderer::Levels()));
    g.probeState = 1;
    g.probeT = Now();
    g.sceneDirty = false;
}
static void Render()
{
    auto* c = g.ctx.Get();
    double cpu0 = Now();
    if (g.uiDirty)
    {
        DrawUI();
        g.uiDirty = false;
    }
    g.timer.begin(c);
    g.curRects.clear();
    g.sceneIsShown = true;

    const float s = g.scale;
    const bool aurora = (g.bgMode == 1) || !g.wallSRV;
    const float maxS = MaxScroll();
    const bool transparentOut = g.overlay && !g.composite;

    FrameCB f{};
    f.view[0] = (float)g.vw; f.view[1] = (float)g.vh; f.view[2] = 1.f / g.vw; f.view[3] = 1.f / g.vh;
    f.time[0] = g.time; f.time[1] = s; f.time[2] = aurora ? 1.f : 0.f;
    if (g.wallSRV)
    {
        float av = (float)g.vw / g.vh, ai = (float)g.wallW / g.wallH, sx = 1, sy = 1;
        if (av > ai) sy = ai / av; else sx = av / ai;
        if (!g.plain) { sx /= 1.10f; sy /= 1.10f; }
        float par = g.plain ? 0.f : (maxS > 0 ? g.scrollPos / maxS - 0.5f : 0.f) * 0.08f * sy;
        f.wall[0] = sx / g.vw; f.wall[1] = sy / g.vh; f.wall[2] = 0.5f - 0.5f * sx; f.wall[3] = 0.5f - 0.5f * sy + par;
    }
    f.content[0] = floorf((g.vw - g.content.w) * 0.5f); f.content[1] = floorf(-g.scrollPos * s + 0.5f) ;
    f.content[2] = (float)std::max(g.content.w, 1); f.content[3] = (float)std::max(g.content.h, 1);
    if (g.plain) f.content[0] = -1e6f;
    c->UpdateSubresource(g.cbFrame.Get(), 0, nullptr, &f, 0, 0);

    // fixed state (Direct2D shares the context, so set everything every frame)
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g.vsFull.Get(), nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0);
    c->HSSetShader(nullptr, nullptr, 0);
    c->DSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cbs[2] = {g.cbFrame.Get(), g.cbPass.Get()};
    c->VSSetConstantBuffers(0, 2, cbs);
    c->PSSetConstantBuffers(0, 2, cbs);
    ID3D11SamplerState* smp = g.sLin.Get();
    c->PSSetSamplers(0, 1, &smp);
    c->RSSetState(g.rs.Get());
    c->OMSetDepthStencilState(g.dsOff.Get(), 0);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);

    // 1. scene (in desktop mode the scene texture already holds the captured desktop)
    if (!g.overlay)
    {
        Pass(g.scene.rtv.Get(), g.vw, g.vh, g.psScene.Get(), g.wallSRV.Get(), g.content.srv.Get());
        c->Draw(3, 0);
    }
    ID3D11ShaderResourceView* none[4] = {};

    // 2. blur chain (library); the luminance probe reads its deepest level
    {
        HRESULT hr = g.glass.PrepareBackdrop(c, g.scene.srv.Get(), g.vw, g.vh, LookFrost(), s);
        if (FAILED(hr)) Fail("lg::Renderer::PrepareBackdrop", hr, g.glass.LastError());
    }
    ProbePoll();
    ProbeIssue(c);

    // 3. glass shapes
    std::vector<Shape> shapes;
    shapes.reserve(8);
    BuildBaseShapes(shapes);
    std::vector<lg::Shape> base;
    for (const Shape& sh : shapes) base.push_back(ToLg(sh));
    std::vector<lg::Shape> lenses;

    const float tabA = clampv(g.lensAmt.x, 0.f, 1.3f), slA = clampv(g.sLensAmt.x, 0.f, 1.3f);
    const float tabOp = smooth(0.0f, 0.22f, tabA), slOp = smooth(0.0f, 0.25f, slA);
    float lensOpacity[2] = {};
    ID3D11ShaderResourceView* lensBackdrop[2] = {};
    bool tabLens = false;
    if (tabOp > 0.004f)
    {
        // The selection lens. Touched, the platter lifts off the bar as a clear pebble of
        // glass (106 x 80) that stays glued to the pointer. Measured from the real thing:
        //  - it is taller than the bar. Its rim pulls the surroundings inward, so under the
        //    lens the bar looks narrower: its edge steps in by about 4 pt, and the strip
        //    between that edge and the lens outline shows what lies outside the bar;
        //  - the icon and label are not behind the lens but on it: a touch larger, in the
        //    accent colour, and never bent (they come from the mask in uiSel);
        //  - at either end it hangs over the bar's end by about 10 pt before it starts to
        //    squash (narrower and taller, like a drop).
        float a = clampv(tabA, 0.f, 1.f);
        float hx = lerpf(41.5f, 53.f, a), hy = lerpf((kTabH - 6) * 0.5f, 40.f, a), cx = g.lensX.x;
        float st = clampv(fabsf(g.lensX.v) / 3200.f, 0.f, 0.22f);
        hx *= 1 + st;
        hy *= 1 - 0.5f * st;
        float pr = clampv(g.press[2].x, 0.f, 1.3f);
        const float hang = 11 * a;
        float barL = g.rTab.x - 7 * pr - hang, barR = g.rTab.x + g.rTab.w + 7 * pr + hang;
        float overL = barL - (cx - hx), overR = (cx + hx) - barR, over = std::max(overL, overR);
        if (over > 0)
        {
            float dir = overL > overR ? 1.f : -1.f, sq = std::min(over, hx * 0.30f), before = hx;
            hx -= sq * 0.5f;
            cx += dir * (sq * 0.5f + (over - sq));
            hy *= std::min(1 + 1.5f * (before / hx - 1), 1.25f);
        }
        Shape sh{};
        sh.cx = cx; sh.cy = g.rTab.cy(); sh.hx = hx; sh.hy = hy;
        // from a capsule (the platter) to a pebble: round sides, flatter on top and bottom
        sh.radius = hy; sh.n = lerpf(2.0f, 2.5f, a); sh.k = 1;
        sh.frost = 0; sh.tint = 0; sh.lens = 0.07f * a; sh.press = 0.10f * a;
        sh.refr = -0.15f * a;      // negative: the rim samples outward and pulls the outside in
        sh.bezelAbs = 26;          // a wide rim; it only bends the glass behind, not the label
        sh.pol = g.pol[ElTab].x; sh.rim = 0.10f; sh.dispAdd = 0.32f;
        lensOpacity[lenses.size()] = tabOp;
        lensBackdrop[lenses.size()] = g.bare.srv.Get(); // the bar without its icons
        tabLens = true;
        lenses.push_back(ToLg(sh));
    }
    if (slOp > 0.004f)
    {
        float x0, x1, cy;
        SliderTrack(g.sliderIdx, x0, x1, cy);
        Shape sh{};
        sh.cx = SliderThumbX(g.sliderIdx); sh.cy = cy;
        sh.hx = 16 + 12 * slA; sh.hy = 10 + 8 * slA;
        sh.radius = sh.hy; sh.n = 2; sh.k = 1;
        sh.frost = 0; sh.tint = 0; sh.refr = -0.22f; sh.lens = 0.14f * slA; sh.press = 0.5f * slA;
        sh.bezelAbs = 6; sh.pol = 1; sh.rim = 0.45f; sh.dispAdd = 0.08f;
        lensOpacity[lenses.size()] = slOp;
        lensBackdrop[lenses.size()] = g.comp.srv.Get(); // the card with its slider track
        lenses.push_back(ToLg(sh));
    }
    const bool lens = !lenses.empty();
    const lg::Material material = GlassMaterial();

    // Draws through the library; with premultiplied sRGB output (the transparent desktop
    // window) the covered rectangles are kept for partial presentation.
    auto draw = [&](ID3D11RenderTargetView* target, bool premulSrgb, bool lensLayer, ID3D11RenderTargetView* plainTarget = nullptr)
    {
        lg::DrawParams p;
        p.target = target;
        p.width = g.vw;
        p.height = g.vh;
        p.scale = s;
        p.premultipliedSrgbOutput = premulSrgb;
        lg::Rect rects[16];
        int drawn = 0;
        if (!lensLayer)
        {
            p.overlay = g.ui.srv.Get(); // HUD, buttons, labels
            p.plainTarget = plainTarget;
            drawn = g.glass.Draw(c, p, base.data(), (int)base.size(), material, rects, 16);
        }
        else
        {
            // each lens refracts the finished base layer, no blur. The tab lens refracts the
            // bar without its icons and draws them itself from the mask, so they stay straight
            p.layer = lg::Layer::Lens;
            p.overlay = g.uiSel.srv.Get();
            for (size_t i = 0; i < lenses.size() && drawn < 16; i++)
            {
                p.opacity = lensOpacity[i];
                p.backdrop = lensBackdrop[i];
                drawn += g.glass.Draw(c, p, &lenses[i], 1, material, rects + drawn, 16 - drawn);
            }
        }
        if (premulSrgb)
            for (int i = 0; i < std::min(drawn, 16); i++)
                g.curRects.push_back(RECT{rects[i].left, rects[i].top, rects[i].right, rects[i].bottom});
    };

    c->PSSetShaderResources(0, 4, none);
    c->OMSetRenderTargets(0, nullptr, nullptr);
    if (!transparentOut)
    {
        // opaque output: glass is drawn over a copy of the scene
        c->CopyResource(lens ? g.comp.tex.Get() : g.backTex.Get(), g.scene.tex.Get());
        if (tabLens) c->CopyResource(g.bare.tex.Get(), g.scene.tex.Get());
        draw(lens ? g.comp.rtv.Get() : g.backRTV.Get(), false, false, tabLens ? g.bare.rtv.Get() : nullptr);
        if (lens)
        {
            // 4. lenses over the finished base layer
            c->CopyResource(g.backTex.Get(), g.comp.tex.Get());
            draw(g.backRTV.Get(), false, true);
        }
    }
    else
    {
        // transparent output: only the glass is drawn, the real desktop shows around it
        if (lens)
        {
            c->CopyResource(g.comp.tex.Get(), g.scene.tex.Get());
            if (tabLens) c->CopyResource(g.bare.tex.Get(), g.scene.tex.Get());
            draw(g.comp.rtv.Get(), false, false, tabLens ? g.bare.rtv.Get() : nullptr);
        }
        const float clear[4] = {0, 0, 0, 0};
        c->ClearRenderTargetView(g.backRTVRaw.Get(), clear);
        draw(g.backRTVRaw.Get(), true, false);
        if (lens) draw(g.backRTVRaw.Get(), true, true);
    }
    g.timer.end(c);
    g.cpuMsSum += (Now() - cpu0) * 1000.0;
    g.cpuSamples++;
    g.renderedFrames++;
}
static void Frame()
{
    if (g.vw <= 0 || g.vh <= 0 || !g.swap) return;
    double now = Now();
    float dt = (float)clampv(now - g.lastT, 0.0, 0.05);
    if (now - g.lastT > 0.25)
    {
        g.fpsT0 = now; // coming back from idle: restart the fps window
        g.fpsFrames = 0;
    }
    g.lastT = now;
    Update(dt);
    Render();
    if (g.overlay && !g.firstPresent && !g.curRects.empty())
    {
        // Tell the compositor exactly which rectangles changed: where the glass is now and
        // where it was last frame. Everything else is transparent in both frames.
        g.sentRects = g.curRects;
        g.sentRects.insert(g.sentRects.end(), g.prevRects.begin(), g.prevRects.end());
        DXGI_PRESENT_PARAMETERS pp{};
        pp.DirtyRectsCount = (UINT)g.sentRects.size();
        pp.pDirtyRects = g.sentRects.data();
        g.swap->Present1(1, 0, &pp);
    }
    else
    {
        g.sentRects.assign(1, RECT{0, 0, g.vw, g.vh});
        g.swap->Present(1, 0);
    }
    g.firstPresent = false;
    g.prevRects = g.curRects;
    g.selfPending = g.overlay;
    g.fpsFrames++;
    if (now - g.fpsT0 >= 0.5)
    {
        g.fps = (float)(g.fpsFrames / (now - g.fpsT0));
        g.fpsFrames = 0;
        g.fpsT0 = now;
        g.gpuMs = (float)g.timer.lastMs;
        g.uiDirty = true;
    }
}

static void SavePng(const wchar_t* path)
{
    D3D11_TEXTURE2D_DESC d;
    g.backTex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    CHK(g.dev->CreateTexture2D(&d, nullptr, &st));
    g.ctx->CopyResource(st.Get(), g.backTex.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    CHK(g.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m));
    std::vector<BYTE> px((size_t)d.Width * d.Height * 4);
    for (UINT y = 0; y < d.Height; y++)
    {
        const BYTE* srcRow = (const BYTE*)m.pData + (size_t)y * m.RowPitch;
        BYTE* dst = px.data() + (size_t)y * d.Width * 4;
        memcpy(dst, srcRow, (size_t)d.Width * 4);
        for (UINT x = 0; x < d.Width; x++) dst[x * 4 + 3] = 255; // a captured desktop has undefined alpha
    }
    g.ctx->Unmap(st.Get(), 0);
    ComPtr<IWICStream> stream;
    CHK(g.wic->CreateStream(&stream));
    CHK(stream->InitializeFromFilename(path, GENERIC_WRITE));
    ComPtr<IWICBitmapEncoder> enc;
    CHK(g.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc));
    CHK(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> fr;
    CHK(enc->CreateNewFrame(&fr, nullptr));
    CHK(fr->Initialize(nullptr));
    CHK(fr->SetSize(d.Width, d.Height));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    CHK(fr->SetPixelFormat(&fmt));
    CHK(fr->WritePixels(d.Height, d.Width * 4, (UINT)px.size(), px.data()));
    CHK(fr->Commit());
    CHK(enc->Commit());
}

// ------------------------------------------------------------------ input

static int HitButton(float x, float y)
{
    if (g.rTop.has(x, y)) return clampv((int)((x - g.rTop.x - 4) / 48), 0, TopCount() - 1);
    if (!g.overlay && !g.plain)
    {
        float dx = x - g.rPlay.cx(), dy = y - g.rPlay.cy();
        if (dx * dx + dy * dy < 32 * 32) return kPlayBtn;
    }
    return -1;
}

// True when the point is on any piece of glass (used to decide click-through in desktop mode).
static bool HitGlass(float x, float y)
{
    std::vector<Shape> shapes;
    BuildBaseShapes(shapes);
    for (const Shape& s : shapes)
    {
        float r = std::min(s.radius, std::min(s.hx, s.hy));
        float dx = fabsf(x - s.cx) - s.hx + r, dy = fabsf(y - s.cy) - s.hy + r;
        float d = (dx > 0 && dy > 0) ? sqrtf(dx * dx + dy * dy) - r : std::max(dx, dy) - r;
        if (d < 3) return true;
    }
    return false;
}

// Desktop mode: the window ignores the mouse everywhere except over the glass.
static void UpdateClickThrough()
{
    POINT p;
    if (!GetCursorPos(&p)) return;
    ScreenToClient(g.hwnd, &p);
    float x = p.x / g.scale, y = p.y / g.scale;
    bool over = g.drag != DragNone || HitGlass(x, y);
    if (over == g.clickThrough)
    {
        g.clickThrough = !over;
        LONG_PTR ex = GetWindowLongPtrW(g.hwnd, GWL_EXSTYLE);
        ex = over ? (ex & ~(LONG_PTR)WS_EX_TRANSPARENT) : (ex | WS_EX_TRANSPARENT);
        SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE, ex);
        if (!over && g.hoverBtn != -1)
        {
            g.hoverBtn = -1;
            Invalidate();
        }
    }
}

static void SetSliderFromX(float x)
{
    float x0, x1, cy;
    SliderTrack(g.sliderIdx, x0, x1, cy);
    float t = clampv((x - x0) / (x1 - x0), 0.f, 1.f);
    *SliderPtr(g.tgt, g.sliderIdx) = lerpf(kSliderLo[g.sliderIdx], kSliderHi[g.sliderIdx], t);
    Invalidate();
}

// Window mode and desktop mode need different windows and swap chains, so switching
// starts a second copy of the program in the other mode and closes this one.
static void Relaunch(bool desktop)
{
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return;
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
    if (desktop) cmd += L" --desktop";
    cmd += L" --tab " + std::to_wstring(g.tabSel) + L" --appearance " + std::to_wstring(g.appearance);
    if (!g.highPerf) cmd += L" --gpu low"; // desktop mode ignores it, but it comes back with the window
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DestroyWindow(g.hwnd);
    }
}

static void DoAct(Act a)
{
    switch (a)
    {
    case ActAppearance:
        g.appearance = (g.appearance + 1) % 3;
        g.sceneDirty = true;
        break;
    case ActBackground:
        g.bgMode = (g.bgMode + 1) % 2;
        g.sceneDirty = true;
        break;
    case ActPanel:
        g.panelOn = !g.panelOn;
        g.cardT.target = g.panelOn ? 1.f : 0.f;
        break;
    case ActPlay: g.playing = !g.playing; break;
    case ActGpu: SwitchGpu(); return;
    case ActDesktop: Relaunch(true); return;
    case ActWindow: Relaunch(false); return;
    case ActClose: DestroyWindow(g.hwnd); return;
    }
    Invalidate();
}

static void OnMouseDown(float x, float y)
{
    g.mx = x;
    g.my = y;
    SetCapture(g.hwnd);
    if (g.panelOn && g.cardT.x > 0.9f && g.rCard.has(x, y))
    {
        for (int i = 0; i < 5; i++)
        {
            float top = g.rCard.y + 56 + i * 56.f;
            if (y >= top + 18 && y < top + 56)
            {
                g.drag = DragSlider;
                g.sliderIdx = i;
                g.sLensAmt.target = 1;
                SetSliderFromX(x);
                return;
            }
        }
        g.drag = DragButton; // swallow clicks on the card body
        g.pressedBtn = -1;
        return;
    }
    int b = HitButton(x, y);
    if (b >= 0)
    {
        g.drag = DragButton;
        g.pressedBtn = b;
        g.press[b == kPlayBtn ? 3 : 1].target = 1;
        Invalidate();
        return;
    }
    if (g.rTab.has(x, y))
    {
        g.drag = DragTab;
        g.lensAmt.target = 1;
        g.lensX.target = clampv(x, TabX(0) - 19, TabX(kTabN - 1) + 19); // a little give past either end
        g.press[2].target = 1;
        Invalidate();
        return;
    }
    float dx = x - g.blobX.x, dy = y - g.blobY.x;
    if (dx * dx + dy * dy < 80 * 80)
    {
        g.drag = DragBlob;
        g.grabX = g.blobX.x - x;
        g.grabY = g.blobY.x - y;
        g.press[4].target = 1;
        return;
    }
    if (g.overlay)
    {
        g.drag = DragButton; // glass with nothing to do under the pointer
        g.pressedBtn = -1;
        return;
    }
    g.drag = DragScroll;
    g.dragStartY = y;
    g.scrollStart = g.scrollTarget;
    g.scrollVel = 0;
}

static void OnMouseMove(float x, float y)
{
    float py = g.my;
    g.mx = x;
    g.my = y;
    g.lxT = clampv(x / (g.vw / g.scale), 0.f, 1.f) - 0.5f;
    g.lyT = clampv(y / (g.vh / g.scale), 0.f, 1.f) - 0.5f;
    switch (g.drag)
    {
    case DragBlob:
        g.blobX.target = clampv(x + g.grabX, 30.f, g.vw / g.scale - 30);
        g.blobY.target = clampv(y + g.grabY, 30.f, g.vh / g.scale - 30);
        break;
    case DragTab:
        g.lensX.target = clampv(x, TabX(0) - 19, TabX(kTabN - 1) + 19); // a little give past either end
        break;
    case DragSlider:
        SetSliderFromX(x);
        break;
    case DragScroll:
        g.scrollTarget = g.scrollStart - (y - g.dragStartY);
        g.scrollVel = lerpf(g.scrollVel, -(y - py), 0.5f);
        break;
    case DragNone:
    {
        int hb = HitButton(x, y);
        if (hb != g.hoverBtn)
        {
            g.hoverBtn = hb;
            Invalidate();
        }
        break;
    }
    default: break;
    }
}

static void OnMouseUp(float x, float y)
{
    int fire = -1;
    switch (g.drag)
    {
    case DragButton:
        if (g.pressedBtn >= 0 && HitButton(x, y) == g.pressedBtn) fire = g.pressedBtn;
        g.pressedBtn = -1;
        break;
    case DragTab:
    {
        int i = clampv((int)floorf((g.lensX.target - g.rTab.x - kTabPad) / kTabItem), 0, kTabN - 1);
        ApplyPreset(i);
        g.lensX.target = TabX(i);
        g.lensAmt.target = 0;
        break;
    }
    case DragSlider: g.sLensAmt.target = 0; break;
    case DragScroll: g.scrollTarget += g.scrollVel * 14; break;
    default: break;
    }
    for (auto& p : g.press) p.target = 0;
    g.drag = DragNone;
    ReleaseCapture();
    Invalidate();
    if (fire >= 0) DoAct(fire == kPlayBtn ? ActPlay : TopAct(fire)); // last: may close the window or rebuild the device
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED)
        {
            Resize(LOWORD(lp), HIWORD(lp));
            if (g.inSizeMove) Frame();
        }
        return 0;
    case WM_ENTERSIZEMOVE:
        g.inSizeMove = true;
        SetTimer(hwnd, 1, 1, nullptr);
        return 0;
    case WM_EXITSIZEMOVE:
        g.inSizeMove = false;
        KillTimer(hwnd, 1);
        g.lastT = Now();
        return 0;
    case WM_TIMER:
        if (wp == 1 && g.inSizeMove && (Animating() || g.redraw > 0 || ProbeWantsFrame())) Frame();
        if (wp == 2 && g.overlay) UpdateClickThrough();
        return 0;
    case WM_DPICHANGED:
    {
        if (g.overlay) return 0;
        g.scale = HIWORD(wp) / 96.f;
        RECT* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        if (g.dev)
        {
            BuildContent();
            if (g.uiBmp) g.uiBmp = TargetBitmap(g.ui.tex.Get());
            if (g.uiSelBmp) g.uiSelBmp = TargetBitmap(g.uiSel.tex.Get());
            g.maskDirty = true;
            Layout();
            Invalidate();
        }
        return 0;
    }
    case WM_DISPLAYCHANGE:
        if (g.overlay && !g.offscreen && g.swap) Relaunch(true); // resolution changed: start over on the new mode
        return 0;
    case WM_GETMINMAXINFO:
    {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = (LONG)(860 * g.scale);
        mm->ptMinTrackSize.y = (LONG)(660 * g.scale);
        if (g_quiet || g.overlay) mm->ptMaxTrackSize.x = mm->ptMaxTrackSize.y = 16384;
        return 0;
    }
    case WM_MOUSEACTIVATE:
        if (g.overlay) return MA_NOACTIVATE;
        break;
    case WM_HOTKEY:
        DestroyWindow(hwnd);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        ValidateRect(hwnd, nullptr);
        g.redraw = std::max(g.redraw, 1);
        return 0;
    case WM_LBUTTONDOWN: OnMouseDown(GET_X_LPARAM(lp) / g.scale, GET_Y_LPARAM(lp) / g.scale); return 0;
    case WM_LBUTTONUP: OnMouseUp(GET_X_LPARAM(lp) / g.scale, GET_Y_LPARAM(lp) / g.scale); return 0;
    case WM_MOUSEMOVE: OnMouseMove(GET_X_LPARAM(lp) / g.scale, GET_Y_LPARAM(lp) / g.scale); return 0;
    case WM_MOUSEWHEEL:
        if (!g.overlay)
        {
            g.scrollTarget -= GET_WHEEL_DELTA_WPARAM(wp) / 120.f * 120.f;
            g.redraw = std::max(g.redraw, 1);
        }
        return 0;
    case WM_KEYDOWN:
        switch (wp)
        {
        case VK_ESCAPE: DestroyWindow(hwnd); break;
        case VK_SPACE: if (!g.overlay) DoAct(ActPlay); break;
        case 'D': DoAct(ActAppearance); break;
        case 'B': if (!g.overlay) DoAct(ActBackground); break;
        case 'H': DoAct(ActPanel); break;
        case 'G': if (!g.overlay) DoAct(ActGpu); break;
        case 'O': DoAct(g.overlay ? ActWindow : ActDesktop); break;
        case 'V': g.look = 1 - g.look; Invalidate(); break;
        case 'R': g.snell = !g.snell; Invalidate(); break;
        case '1': case '2': case '3': case '4': case '5':
            ApplyPreset((int)wp - '1');
            g.lensX.target = TabX(g.tabSel);
            break;
        }
        return 0;
    case WM_DROPFILES:
    {
        wchar_t path[MAX_PATH];
        if (DragQueryFileW((HDROP)wp, 0, path, MAX_PATH) && LoadWallpaper(path)) g.bgMode = 0;
        DragFinish((HDROP)wp);
        Invalidate();
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ------------------------------------------------------------------ entry

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // command line (mostly for automated screenshots / benchmarks)
    std::wstring shotPath, benchPath, shaderPath, wallPath, logPath;
    int reqW = 0, reqH = 0, frames = 120, optTab = -1, optSlens = -1;
    Params optGlass{};
    bool haveGlass = false;
    bool debug = false, optBlob = false, noExclude = false, noRender = false;
    int switchGpuAt = -1, switchGpuEvery = 0; // test aids: switch GPU at / every N frames of an offscreen run
    float optLift = 1;
    float optScroll = -1, optLens = -1, blobAtX = 0, blobAtY = 0, optScale = 0, exitAfter = 0;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++)
    {
        std::wstring a = argv[i];
        auto next = [&]() -> const wchar_t* { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--shot") shotPath = next();
        else if (a == L"--bench") benchPath = next();
        else if (a == L"--shader") g.libShaderPath = next();      // the glass (library HLSL)
        else if (a == L"--demo-shader") shaderPath = next();       // the demo's page / desktop shaders
        else if (a == L"--wall") wallPath = next();
        else if (a == L"--log") logPath = next();
        else if (a == L"--ddalog") g_ddaLog = _wfopen(next(), L"wb");
        else if (a == L"--size") swscanf(next(), L"%dx%d", &reqW, &reqH);
        else if (a == L"--frames") frames = _wtoi(next());
        else if (a == L"--gpu")
        {
            std::wstring v = next(); // high (default) or low / integrated
            g.highPerf = !(v == L"low" || v == L"integrated" || v == L"igpu");
        }
        else if (a == L"--switch-gpu-at") switchGpuAt = _wtoi(next());
        else if (a == L"--switch-gpu-every") switchGpuEvery = _wtoi(next());
        else if (a == L"--debug") debug = true;
        else if (a == L"--desktop") g.overlay = true;
        else if (a == L"--no-exclude") noExclude = true;
        else if (a == L"--plain") g.plain = true;
        else if (a == L"--look") g.look = _wtoi(next()) == 26 ? 1 : 0;           // 26 or 27
        else if (a == L"--refraction") g.snell = std::wstring(next()) == L"snell"; // profile or snell
        else if (a == L"--ior") g.ior = (float)_wtof(next());
        else if (a == L"--thickness") g.thickness = (float)_wtof(next());
        else if (a == L"--no-tab-content") g.tabContent = false;
        else if (a == L"--tab-pos") swscanf(next(), L"%f,%f,%f,%f", &g.tabPosX, &g.tabPosY, &g.tabSizeW, &g.tabSizeH); // centre[, size], pixels
        else if (a == L"--norender") noRender = true;
        else if (a == L"--exit-after") exitAfter = (float)_wtof(next());
        else if (a == L"--bg") g.bgMode = _wtoi(next());
        else if (a == L"--appearance") g.appearance = clampv(_wtoi(next()), 0, 2);
        else if (a == L"--dark") g.appearance = _wtoi(next()) != 0 ? 1 : 2;
        else if (a == L"--panel") g.panelOn = _wtoi(next()) != 0;
        else if (a == L"--tab") optTab = _wtoi(next());
        else if (a == L"--glass") // refraction,bezel,frost,dispersion,tint: replaces the preset's values
            haveGlass = swscanf(next(), L"%f,%f,%f,%f,%f", &optGlass.refr, &optGlass.bezel, &optGlass.frost, &optGlass.disp, &optGlass.tint) == 5;
        else if (a == L"--falloff") g.falloff = (float)_wtof(next());
        else if (a == L"--edge") g.edgeOverride = (float)_wtof(next());
        else if (a == L"--specular") g.specOverride = (float)_wtof(next());
        else if (a == L"--saturation") g.satOverride = (float)_wtof(next());
        else if (a == L"--bar-rim") g.barRim = (float)_wtof(next());
        else if (a == L"--dark-tint") g.darkTintOverride = (float)_wtof(next()); // grey level of dark glass, sRGB 0..1
        else if (a == L"--scroll") optScroll = (float)_wtof(next());
        else if (a == L"--lens") optLens = (float)_wtof(next());
        else if (a == L"--lens-lift") optLift = (float)_wtof(next()); // 0..1, how far the lens is lifted
        else if (a == L"--slens") optSlens = _wtoi(next());
        else if (a == L"--scale") optScale = (float)_wtof(next());
        else if (a == L"--blob") { swscanf(next(), L"%f,%f", &blobAtX, &blobAtY); optBlob = true; }
    }
    LocalFree(argv);
    g.offscreen = !shotPath.empty() || !benchPath.empty();
    g.composite = g.offscreen;
    g.probeBlocking = !shotPath.empty();
    g_quiet = g.offscreen;
    if (g.offscreen) g_errPath = (shotPath.empty() ? benchPath : shotPath) + L".err.txt";

    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LiquidGlassDemo";
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    MONITORINFO mi{sizeof mi};
    if (g.overlay)
    {
        // one transparent, always-on-top window over the monitor the pointer is on
        POINT cp{0, 0};
        GetCursorPos(&cp);
        g.mon = MonitorFromPoint(cp, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(g.mon, &mi);
        g.monRect = mi.rcMonitor;
        DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_APPWINDOW;
        // one pixel short of the monitor so the shell does not treat it as a full-screen app
        g.hwnd = CreateWindowExW(ex, wc.lpszClassName, L"Liquid Glass (desktop)", WS_POPUP, g.monRect.left, g.monRect.top,
                                 g.monRect.right - g.monRect.left, g.monRect.bottom - g.monRect.top - 1, nullptr, nullptr, hInst, nullptr);
        if (!g.hwnd) Fail("CreateWindow", HRESULT_FROM_WIN32(GetLastError()));
        SetLayeredWindowAttributes(g.hwnd, 0, 255, LWA_ALPHA);
        g.scale = optScale > 0 ? optScale : GetDpiForWindow(g.hwnd) / 96.f;
        g.safe = {(mi.rcWork.left - g.monRect.left) / g.scale, (mi.rcWork.top - g.monRect.top) / g.scale,
                  (mi.rcWork.right - mi.rcWork.left) / g.scale, (mi.rcWork.bottom - mi.rcWork.top) / g.scale};
        if (!noExclude && !g.offscreen && !SetWindowDisplayAffinity(g.hwnd, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */))
            Fail("SetWindowDisplayAffinity (needs Windows 10 version 2004 or later)", HRESULT_FROM_WIN32(GetLastError()));
        g.playing = false;
    }
    else
    {
        // pick a size in DIPs that fits the primary work area
        g.mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(g.mon, &mi);
        UINT dpi = GetDpiForSystem();
        float sc = dpi / 96.f;
        int workW = mi.rcWork.right - mi.rcWork.left, workH = mi.rcWork.bottom - mi.rcWork.top;
        int cw = reqW ? reqW : std::min((int)(1360 * sc), workW - 80);
        int ch = reqH ? reqH : std::min((int)(860 * sc), workH - 100);
        DWORD style = g.offscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW, ex = WS_EX_ACCEPTFILES;
        RECT wr{0, 0, cw, ch};
        AdjustWindowRectExForDpi(&wr, style, FALSE, ex, dpi);
        int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        g.hwnd = CreateWindowExW(ex, wc.lpszClassName, L"Liquid Glass", style,
                                 mi.rcWork.left + std::max(0, (workW - ww) / 2), mi.rcWork.top + std::max(0, (workH - wh) / 2),
                                 ww, wh, nullptr, nullptr, hInst, nullptr);
        if (!g.hwnd) Fail("CreateWindow", HRESULT_FROM_WIN32(GetLastError()));
        g.scale = optScale > 0 ? optScale : GetDpiForWindow(g.hwnd) / 96.f;
        BOOL on = TRUE;
        DwmSetWindowAttribute(g.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof on);
    }

    g.debugLayer = debug;
    g.shaderPath = shaderPath;
    CreateDevice(g.highPerf, debug, shaderPath);
    InitText();
    if (!g.overlay)
    {
        BuildContent();
        if (!wallPath.empty()) LoadWallpaper(wallPath.c_str());
        if (!g.wallSRV)
        {
            wchar_t wp[MAX_PATH] = L"";
            if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wp, 0) && wp[0]) LoadWallpaper(wp);
        }
    }

    // springs
    g.blobX.k = g.blobY.k = 170; g.blobX.d = g.blobY.d = 15; g.blobX.eps = g.blobY.eps = 0.02f;
    // the selection lens tracks the pointer tightly and settles without swinging back
    g.lensX.k = 620; g.lensX.d = 48; g.lensX.eps = 0.02f;
    g.lensAmt.k = 340; g.lensAmt.d = 35;
    g.sLensAmt.k = 320; g.sLensAmt.d = 26;
    g.cardT.k = 210; g.cardT.d = 21;
    g.cardT.snap(g.panelOn ? 1.f : 0.f);
    for (auto& p : g.press) { p.k = 420; p.d = 26; }
    for (auto& p : g.pol) { p.k = 140; p.d = 24; p.snap(g.appearance == 2 ? -1.f : 1.f); }

    CreateSizeResources();
    UpdateTitle();

    if (optTab >= 0)
    {
        ApplyPreset(optTab);
        g.cur = g.tgt;
        g.lensX.snap(TabX(g.tabSel));
    }
    if (haveGlass)
    {
        optGlass.accent = g.tgt.accent;
        g.tgt = g.cur = optGlass;
    }
    if (optScroll >= 0) g.scrollPos = g.scrollTarget = optScroll;
    if (optBlob) { g.blobX.snap(blobAtX); g.blobY.snap(blobAtY); }
    if (optLens >= 0)
    {
        g.forceLens = true;
        g.lensX.snap(TabX(0) + kTabItem * optLens);
        g.lensAmt.snap(clampv(optLift, 0.f, 1.f));
        g.press[2].snap(1);
    }
    if (optSlens >= 0)
    {
        g.forceSLens = true;
        g.sliderIdx = clampv(optSlens, 0, 4);
        g.sLensAmt.snap(1);
    }

    if (g.overlay)
        for (int i = 0; i < 60 && !AcquireDesktop(50); i++) {} // first desktop image before anything is shown

    auto writeDebugLog = [&]()
    {
        ComPtr<ID3D11InfoQueue> iq;
        if (!debug || FAILED(g.dev.As(&iq))) return;
        std::wstring p = (shotPath.empty() ? (benchPath.empty() ? logPath : benchPath) : shotPath) + L".d3d.txt";
        if (FILE* f = _wfopen(p.c_str(), L"wb"))
        {
            UINT64 n = iq->GetNumStoredMessages();
            fprintf(f, "%llu messages\n", (unsigned long long)n);
            for (UINT64 i = 0; i < n && i < 400; i++)
            {
                SIZE_T len = 0;
                iq->GetMessage(i, nullptr, &len);
                std::vector<char> buf(len);
                D3D11_MESSAGE* m = (D3D11_MESSAGE*)buf.data();
                if (SUCCEEDED(iq->GetMessage(i, m, &len))) fprintf(f, "[%d] %.*s\n", (int)m->Severity, (int)m->DescriptionByteLength, m->pDescription);
            }
            fclose(f);
        }
    };

    if (g.offscreen)
    {
        // Deterministic run on a hidden window: fixed timestep, no vsync.
        const bool bench = !benchPath.empty();
        g.playing = bench && !g.overlay;
        g.fps = 60;
        g.cpuMsSum = 0;
        g.cpuSamples = 0;
        for (int i = 0; i < frames; i++)
        {
            if (bench) g.uiDirty = (i % 30 == 0);
            if (bench && g.overlay) g.sceneDirty = true;
            if (i == switchGpuAt || (switchGpuEvery > 0 && i > 0 && i % switchGpuEvery == 0)) SwitchGpu();
            g.timer.manual = bench;
            Update(1 / 60.f);
            Render();
            g.ctx->Flush();
            if (bench)
            {
                g.timer.read(g.ctx.Get(), (g.timer.idx + GpuTimer::N - 1) % GpuTimer::N, 0, true);
                if (i == 59) { g.timer.sumMs = 0; g.timer.samples = 0; g.cpuMsSum = 0; g.cpuSamples = 0; } // warm-up
            }
        }
        if (bench)
        {
            if (FILE* f = _wfopen(benchPath.c_str(), L"wb"))
            {
                PROCESS_MEMORY_COUNTERS_EX pmc{};
                pmc.cb = sizeof pmc;
                K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof pmc);
                fprintf(f, "adapter: %ls\nresolution: %dx%d (scale %.2f)\nframes: %d\ngpu_ms_avg: %.4f (%d samples)\ncpu_ms_avg: %.4f\n",
                        g.adapterName.c_str(), g.vw, g.vh, g.scale, frames,
                        g.timer.samples ? g.timer.sumMs / g.timer.samples : 0.0, g.timer.samples,
                        g.cpuSamples ? g.cpuMsSum / g.cpuSamples : 0.0);
                fprintf(f, "private_mb: %.0f\n", pmc.PrivateUsage / 1048576.0);
                fclose(f);
            }
        }
        else
            SavePng(shotPath.c_str());
        writeDebugLog();
        return 0;
    }

    const double t0 = Now();
    g.lastT = g.fpsT0 = t0;
    if (g.overlay)
    {
        SetTimer(g.hwnd, 2, 15, nullptr);                        // pointer poll for click-through
        RegisterHotKey(g.hwnd, 1, MOD_CONTROL | MOD_ALT, 'G');   // always-available way out
        ShowWindow(g.hwnd, SW_SHOWNOACTIVATE);
        double lastRender = t0;
        for (;;)
        {
            MSG m;
            bool quit = false;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
            {
                if (m.message == WM_QUIT) quit = true;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (quit || (exitAfter > 0 && Now() - t0 > exitAfter)) break;
            PollDiff();
            ProbePoll();
            const bool anim = Animating() || g.redraw > 0 || ProbeWantsFrame();
            const bool fresh = AcquireDesktop(anim ? 0 : 8); // when idle, this wait is the whole loop
            if (noRender) continue;
            if (fresh || anim)
            {
                if (g.redraw > 0) g.redraw--;
                if (g.idleShown)
                {
                    g.idleShown = false;
                    g.uiDirty = true;
                }
                WaitForSingleObjectEx(g.waitable, 50, FALSE);
                Frame();
                lastRender = Now();
            }
            else if (!g.idleShown && Now() - lastRender > 0.7)
            {
                g.idleShown = true; // one last frame so the HUD says "idle"
                g.uiDirty = true;
                Frame();
            }
        }
    }
    else
    {
        ShowWindow(g.hwnd, SW_SHOW);
        for (;;)
        {
            MSG m;
            bool quit = false;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
            {
                if (m.message == WM_QUIT) quit = true;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (quit || (exitAfter > 0 && Now() - t0 > exitAfter)) break;
            if (Animating() || g.redraw > 0 || ProbeWantsFrame())
            {
                if (g.redraw > 0) g.redraw--;
                g.idleShown = false;
                WaitForSingleObjectEx(g.waitable, 100, FALSE);
                Frame();
            }
            else if (!g.idleShown)
            {
                g.idleShown = true; // one last frame so the HUD says "idle", then stop presenting
                g.uiDirty = true;
                Frame();
            }
            else if (ProbeActive() && g.sceneDirty)
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT); // a measurement is due shortly
            else
                WaitMessage();
        }
    }

    if (g_ddaLog) fclose(g_ddaLog);
    if (!logPath.empty())
    {
        if (FILE* f = _wfopen(logPath.c_str(), L"wb"))
        {
            fprintf(f, "seconds: %.2f\nrendered_frames: %d\ndesktop_frames: %d\necho_frames: %d\nskipped_frames: %d\ndiffs: %d (changed %d)\nadapter: %ls\nsize: %dx%d\n", Now() - t0,
                    g.renderedFrames, g.desktopFrames, g.echoFrames, g.skippedFrames, g.diffsIssued, g.diffsChanged, g.adapterName.c_str(), g.vw, g.vh);
            fclose(f);
        }
        writeDebugLog();
    }
    return 0;
}
