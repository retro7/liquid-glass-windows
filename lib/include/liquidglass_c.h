/* Liquid Glass for Windows - C API
 * https://github.com/retro7/liquid-glass-windows - MIT License
 *
 * A plain C interface over the C++ library, exported from liquidglass.dll, so it can be used
 * from C, C#, Rust, Python, Go and anything else that can call a C function.
 *
 * Two levels:
 *   lg_host_*     Easiest. Give it a window handle, a background image and some shapes; it
 *                 creates its own Direct3D 11 device and draws into the window. No graphics
 *                 knowledge needed.
 *   lg_renderer_* For your own Direct3D 11 renderer: the same functions as lg::Renderer in
 *                 liquidglass.h, with Direct3D objects passed as void*.
 *
 * Functions returning int return 0 on success and a negative HRESULT-like code on failure;
 * lg_last_error() then describes the problem. Every lg_*_init function fills a struct with the
 * same defaults as the C++ API: always call it before setting fields.
 * All positions and sizes are in pixels, colours are linear RGB.
 */
#ifndef LIQUIDGLASS_C_H
#define LIQUIDGLASS_C_H

#include <stdint.h>

#if defined(LG_STATIC)
#define LG_API
#elif defined(LG_BUILD_DLL)
#define LG_API __declspec(dllexport)
#else
#define LG_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define LG_VERSION 0x010200 /* 1.2.0 */

typedef struct lg_shape
{
    float x, y;                   /* centre */
    float half_width, half_height;
    float radius;                 /* corner radius, clamped to the smaller half size */
    float corner_exponent;        /* 2 = circular corners, larger = squarer */
    float merge;                  /* smooth-union distance to other shapes */
    float frost;                  /* 0 sharp, 0.5 lightly blurred, 1 fully frosted */
    float tint;                   /* multiplies lg_material.tint */
    float refraction;             /* multiplies lg_material.refraction; negative = lens */
    float magnify;                /* magnification of the middle, e.g. 0.15 */
    float press;                  /* 0..1 glow under lg_material.pointer */
    float bezel;                  /* rim width; 0 = lg_material.bezel */
    float polarity;               /* +1 dark glass, -1 light glass */
    float rim;                    /* edge highlight strength */
    float dispersion;             /* added to lg_material.dispersion */
} lg_shape;

typedef struct lg_material
{
    float refraction;             /* rim displacement in bezel widths (about 2 mirrors the backdrop) */
    float falloff;                /* how quickly the displacement fades inwards */
    float dispersion;             /* colour separation */
    float bezel;                  /* default rim width */
    float tint;                   /* glass colour coverage, 0..0.94 */
    float saturation;             /* saturation boost through the glass */
    float specular;               /* highlight strength */
    float shadow;                 /* drop shadow opacity */
    float accent[4];              /* linear RGB tint colour + amount */
    float ink[3];                 /* linear RGB colour of the overlay seen through a lens */
    float light_dir[2];           /* normalised direction of the key light */
    float pointer[2];             /* pointer position, for lg_shape.press */
    /* since 1.2.0 */
    int32_t refraction_model;     /* LG_REFRACTION_PROFILE (default) or LG_REFRACTION_SNELL */
    float ior;                    /* Snell model: index of refraction (1.5) */
    float thickness;              /* Snell model: glass thickness at the rim in bezel widths (1.8) */
    float edge_darkening;         /* dark band inside the rim (0.08) */
    float dark_tint[3];           /* glass colour of dark glass, sRGB 0..1 */
    float light_tint[3];          /* glass colour of light glass, sRGB 0..1 */
} lg_material;

enum
{
    LG_REFRACTION_PROFILE = 0,    /* tuned displacement profile, matches the reference recordings */
    LG_REFRACTION_SNELL = 1       /* physically based convex rim (lenses keep the profile model) */
};

enum
{
    LG_LOOK_IOS27 = 0,            /* the defaults: tuned against iOS 27 recordings, slider near More Clear */
    LG_LOOK_IOS26 = 1             /* an estimate of iOS 26 (no darkened edge, softer highlights) */
};

enum
{
    LG_LAYER_BASE = 0,            /* glass; the overlay is composited on top */
    LG_LAYER_LENS = 1             /* clear lens: refracts backdrop_srv; the overlay is a mask of the content on
                                     the lens, magnified but never bent, coloured with lg_material.ink */
};

typedef struct lg_draw_params
{
    void* target_rtv;             /* ID3D11RenderTargetView* (sRGB view) */
    int32_t width, height;
    float scale;                  /* DPI scale, 1 at 96 dpi */
    float opacity;
    int32_t layer;                /* LG_LAYER_* */
    void* overlay_srv;            /* optional ID3D11ShaderResourceView*, premultiplied BGRA */
    void* backdrop_srv;           /* optional override of the prepared backdrop */
    int32_t premultiplied_srgb_output;
    void* plain_target_rtv;       /* optional second ID3D11RenderTargetView* that receives the glass without
                                     the overlay; use it as the backdrop of a lens (since 1.2.0) */
} lg_draw_params;

typedef struct lg_rect
{
    int32_t left, top, right, bottom;
} lg_rect;

typedef struct lg_renderer lg_renderer;
typedef struct lg_host lg_host;

LG_API uint32_t lg_version(void);
LG_API const char* lg_last_error(void); /* last error on the calling thread, UTF-8 */

LG_API void lg_shape_init(lg_shape* shape);
LG_API void lg_material_init(lg_material* material);
/* Defaults for an LG_LOOK_*; returns the factor to apply to frost values tuned for iOS 27. */
LG_API float lg_material_init_look(lg_material* material, int32_t look);
LG_API void lg_draw_params_init(lg_draw_params* params);

/* ---------------------------------------------------------------- window host */

enum
{
    LG_HOST_INTEGRATED_GPU = 1,   /* use the power-saving GPU (default: the discrete GPU) */
    LG_HOST_NO_VSYNC = 2          /* present without waiting for the display */
};

/* Draws into `hwnd` (an HWND). The window should not paint its own background. */
LG_API lg_host* lg_host_create(void* hwnd, uint32_t flags);
LG_API void lg_host_destroy(lg_host* host);

/* The image behind the glass, scaled to cover the window. 32-bit BGRA rows (System.Drawing
 * Format32bppArgb / Format32bppRgb, Windows DIBs). Alpha is ignored. Copied immediately. */
LG_API int lg_host_set_backdrop_bgra(lg_host* host, const void* pixels, int32_t width, int32_t height, int32_t stride);

/* Optional text and icons drawn on the glass: premultiplied BGRA (System.Drawing
 * Format32bppPArgb), in window pixels. Pass NULL to remove. Under a lens it is shown
 * undistorted, slightly magnified, in the ink colour (lg_material.ink). */
LG_API int lg_host_set_overlay_bgra(lg_host* host, const void* pixels, int32_t width, int32_t height, int32_t stride);

/* Draws one frame and shows it. `shapes` are normal glass; `lenses` (optional) are clear
 * lenses drawn on top of them. `frost` widens the blur (0..1); `scale` is the DPI scale.
 * The window size is picked up automatically. */
LG_API int lg_host_render(lg_host* host, const lg_shape* shapes, int32_t shape_count, const lg_shape* lenses,
                          int32_t lens_count, const lg_material* material, float frost, float scale);

LG_API const char* lg_host_adapter_name(lg_host* host); /* UTF-8 name of the GPU in use */

/* ---------------------------------------------------------------- your own Direct3D 11 renderer */

LG_API lg_renderer* lg_renderer_create(void* d3d11_device);
LG_API void lg_renderer_destroy(lg_renderer* renderer);
LG_API int lg_renderer_prepare_backdrop(lg_renderer* renderer, void* d3d11_context, void* backdrop_srv, int32_t width,
                                        int32_t height, float frost, float scale);
/* Returns the number of glass groups drawn (>= 0), or a negative code. */
LG_API int lg_renderer_draw(lg_renderer* renderer, void* d3d11_context, const lg_draw_params* params,
                            const lg_shape* shapes, int32_t count, const lg_material* material, lg_rect* out_rects,
                            int32_t max_rects);

#ifdef __cplusplus
}
#endif

#endif /* LIQUIDGLASS_C_H */
