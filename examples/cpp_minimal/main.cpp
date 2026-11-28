// Liquid Glass - the smallest C++ example (about 150 lines).
//
// A window with a colourful background, a glass bar along the bottom and a round piece of
// glass that follows the mouse and flows into the bar when it gets close. Hold the left button
// for the touch glow. Everything Direct3D here is ordinary set-up code; the library calls are
// marked with "<-- Liquid Glass".
//
// Build: part of build.bat (or the "minimal" CMake target). Link liquidglass_static.lib and
// define LG_STATIC, or link liquidglass.lib and ship liquidglass.dll.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cmath>
#include <vector>

#include "liquidglass.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;

static float g_mouseX = 300, g_mouseY = 250, g_press = 0;
static bool g_down = false;

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MOUSEMOVE: g_mouseX = (float)GET_X_LPARAM(lp); g_mouseY = (float)GET_Y_LPARAM(lp); return 0;
    case WM_LBUTTONDOWN: g_down = true; SetCapture(hwnd); return 0;
    case WM_LBUTTONUP: g_down = false; ReleaseCapture(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// A colourful backdrop made on the CPU: diagonal colour bands and a checkerboard strip,
// so the refraction is easy to see. Any texture you render works the same way.
static ComPtr<ID3D11ShaderResourceView> MakeBackdrop(ID3D11Device* dev, int w, int h, ComPtr<ID3D11Texture2D>& tex)
{
    std::vector<UINT> px((size_t)w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            float t = (x + y) * 0.012f;
            BYTE r = (BYTE)(127 + 127 * sinf(t)), gch = (BYTE)(127 + 127 * sinf(t + 2.1f)), b = (BYTE)(127 + 127 * sinf(t + 4.2f));
            if (y > h / 2 - 40 && y < h / 2 + 40) r = gch = b = (((x / 20) + (y / 20)) & 1) ? 20 : 235;
            px[(size_t)y * w + x] = 0xFF000000u | (r << 16) | (gch << 8) | b; // BGRA in memory
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS; // copyable into the swap chain; read through an sRGB view
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px.data(), (UINT)w * 4, 0};
    dev->CreateTexture2D(&td, &init, &tex);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; // decode to linear colour, as the library expects
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> srv;
    dev->CreateShaderResourceView(tex.Get(), &sd, &srv);
    return srv;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    const int W = 900, H = 560;
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LiquidGlassMinimal";
    RegisterClassW(&wc);
    RECT r{0, 0, W, H};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME, FALSE);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Liquid Glass - minimal example", WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);

    // --- ordinary Direct3D 11 set-up: device, swap chain, an sRGB view of the back buffer
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
        return 1;
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    dev.As(&dxgiDev);
    dxgiDev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = W; sd.Height = H;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swap;
    if (FAILED(factory->CreateSwapChainForHwnd(dev.Get(), hwnd, &sd, nullptr, nullptr, &swap))) return 1;
    ComPtr<ID3D11Texture2D> back;
    swap->GetBuffer(0, IID_PPV_ARGS(&back));
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; // encode back to sRGB on write
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    dev->CreateRenderTargetView(back.Get(), &rd, &rtv);

    ComPtr<ID3D11Texture2D> backdropTex;
    ComPtr<ID3D11ShaderResourceView> backdrop = MakeBackdrop(dev.Get(), W, H, backdropTex);

    lg::Renderer glass;                                   // <-- Liquid Glass
    if (FAILED(glass.Initialize(dev.Get())))              // <-- Liquid Glass
    {
        MessageBoxA(hwnd, glass.LastError(), "Liquid Glass", MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);

    for (;;)
    {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        {
            if (m.message == WM_QUIT) return 0;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        g_press += ((g_down ? 1.f : 0.f) - g_press) * 0.2f;

        // 1. your scene goes into the back buffer (here: just the backdrop image)
        ctx->CopyResource(back.Get(), backdropTex.Get());

        // 2. the library blurs it once per frame...
        glass.PrepareBackdrop(ctx.Get(), backdrop.Get(), W, H, 0.4f, 1.0f);   // <-- Liquid Glass

        // 3. ...and draws the glass on top
        lg::Shape bar;
        bar.x = W * 0.5f; bar.y = H - 60.f;
        bar.halfWidth = 260; bar.halfHeight = 32; bar.radius = 32;
        bar.merge = 40;                    // flows into anything closer than 40 px
        bar.frost = 0.45f;
        bar.bezel = 11;

        lg::Shape drop;
        drop.x = g_mouseX; drop.y = g_mouseY;
        drop.halfWidth = drop.halfHeight = drop.radius = 70;
        drop.merge = 40;
        drop.tint = 0.15f;                 // clear glass
        drop.bezel = 26;                   // a wide, lens-like rim
        drop.press = g_press;

        lg::Shape shapes[] = {bar, drop};
        lg::Material material;             // the defaults look like dark iOS glass
        material.pointer[0] = g_mouseX;
        material.pointer[1] = g_mouseY;

        lg::DrawParams p;
        p.target = rtv.Get();
        p.width = W;
        p.height = H;
        glass.Draw(ctx.Get(), p, shapes, 2, material);    // <-- Liquid Glass

        swap->Present(1, 0);
    }
}
