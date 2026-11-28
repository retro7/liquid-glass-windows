// Liquid Glass for Windows - C++ API (Direct3D 11)
// https://github.com/retro7/liquid-glass-windows - MIT License
//
// Draws Liquid Glass shapes over a backdrop you already rendered.
//
//   lg::Renderer glass;
//   glass.Initialize(device);
//   ...each frame:
//   glass.PrepareBackdrop(context, backdropSrv, width, height, frost, dpiScale);
//   // put the backdrop in the render target yourself (copy or draw it), then:
//   lg::DrawParams p;  p.target = rtv;  p.width = width;  p.height = height;  p.scale = dpiScale;
//   glass.Draw(context, p, shapes, shapeCount, material);
//
// All positions and sizes are in pixels of the render target. Colours are linear.
// The backdrop SRV should decode to linear colour (use an *_SRGB view of an 8-bit texture),
// and the render target view should encode to sRGB (an *_SRGB view), unless you ask for
// premultiplied sRGB output for a transparent swap chain (see DrawParams).
//
// The renderer sets all the pipeline state it needs and leaves no shader resource or render
// target bound when it returns. It does not restore your previous state.
// For a C API (and C#, Rust, Python...) see liquidglass_c.h.

#pragma once

#include <d3d11.h>

namespace lg
{

// One piece of glass. Pieces whose gap is smaller than `merge` flow into each other
// (smooth union); everything else is drawn separately.
struct Shape
{
    float x = 0, y = 0;                 // centre
    float halfWidth = 50, halfHeight = 50;
    float radius = 50;                  // corner radius, clamped to the smaller half size
    float cornerExponent = 2;           // 2 = circular corners, larger = squarer (Apple uses about 2.5-3)
    float merge = 0;                    // smooth-union distance to other shapes, pixels
    float frost = 0;                    // 0 = sharp backdrop, 0.5 = lightly blurred, 1 = fully frosted
    float tint = 1;                     // multiplies Material::tint
    float refraction = 1;               // multiplies Material::refraction; negative turns it into a
                                        // lens whose rim pulls the surroundings in (its very edge
                                        // stays put, so outlines passing under it stay connected)
    float magnify = 0;                  // magnification of what is seen through it, e.g. 0.07 = 7 %
    float press = 0;                    // 0..1, a faint glow under Material::pointer
    float bezel = 0;                    // width of the curved rim in pixels; 0 = Material::bezel
    float polarity = 1;                 // +1 dark glass (for light labels), -1 light glass (dark labels)
    float rim = 0.45f;                  // strength of the edge highlight
    float dispersion = 0;               // added to Material::dispersion (rainbow along the rim)
};

// How the rim bends the backdrop.
enum class Refraction : int
{
    Profile = 0, // tuned displacement: refraction * bezel * (1 - depth/bezel)^falloff. Matches the
                 // reference recordings (a near 1:1 mirrored band along the rim)
    Snell = 1    // physically based: a convex squircle rim of glass (index Material::ior) seen
                 // straight on. Strongest right at the edge, gone within about half the bezel
};

// Settings shared by every shape in one Draw call.
struct Material
{
    float refraction = 2.0f;            // rim displacement in bezel widths; about 2 mirrors the backdrop at the rim
    float falloff = 1.35f;              // how quickly the displacement fades from the rim inwards
    float dispersion = 0.03f;           // colour separation of the refraction
    float bezel = 11;                   // default rim width in pixels
    float tint = 0.72f;                 // how much of the glass colour covers the backdrop, 0..0.94
    float saturation = 1.35f;           // saturation boost of what is seen through the glass
    float specular = 1;                 // strength of all highlights
    float shadow = 0.3f;                // drop shadow opacity
    float accent[4] = {0, 0.19f, 1, 0}; // linear RGB tint colour and how much of it to use (0..1)
    float ink[3] = {0, 0.194f, 1};      // linear RGB colour of the content mask drawn on a lens
    float lightDir[2] = {0.f, -1.f};    // axis of the two opposite highlights (screen space, normalised)
    float pointer[2] = {-1e5f, -1e5f};  // pointer position in pixels, for Shape::press
    // --- since 1.2.0 ---
    Refraction refractionModel = Refraction::Profile; // applies to shapes with positive refraction;
                                        // lenses (negative refraction) always use the Profile model
    float ior = 1.5f;                   // Snell model: index of refraction
    float thickness = 1.8f;             // Snell model: glass thickness at the rim, in bezel widths.
                                        // Scaled by refraction / 2, so refraction = 2 is physical
    float edgeDarkening = 0.08f;        // dark band just inside the rim that gives the edge its depth
    float darkTint[3] = {0.124f, 0.124f, 0.132f};  // glass colour of dark glass (sRGB 0..1), mixed in by `tint`
    float lightTint[3] = {0.970f, 0.970f, 0.980f}; // glass colour of light glass (sRGB 0..1)
};

// Material defaults for a version of Apple's design. Ios27 is what Material{} already is: tuned
// against screen recordings of iOS 27 with the glass slider near "More Clear". Ios26 is an
// ESTIMATE derived from what Apple says iOS 27 changed (WWDC26: more diffusion, a darkened edge,
// brighter specular highlights); no iOS 26 recording was measured. For Ios26 also use about
// 20 % less frost (Shape::frost and the frost given to PrepareBackdrop).
enum class Look : int
{
    Ios27 = 0,
    Ios26 = 1
};
Material MaterialFor(Look look);
float FrostFor(Look look, float ios27Frost); // the frost to use for `look`, given the iOS 27 value

enum class Layer
{
    Base, // normal glass: frosting available; DrawParams::overlay is composited on top (icons, text)
    Lens  // clear lens over glass: no frosting. DrawParams::backdrop is what it refracts (its rim bends
          // it, its middle magnifies it). DrawParams::overlay is a mask (alpha) of the content that lies
          // on the lens: it is magnified by Shape::magnify but never bent, and coloured with Material::ink
};

struct DrawParams
{
    ID3D11RenderTargetView* target = nullptr; // where the glass is blended (premultiplied "over")
    int width = 0, height = 0;                // size of the render target
    float scale = 1;                          // DPI scale (1 at 96 dpi); sizes rims, shadows and highlights
    float opacity = 1;                        // fades the whole draw
    Layer layer = Layer::Base;
    ID3D11ShaderResourceView* overlay = nullptr;  // optional, premultiplied BGRA, same size as the target
    ID3D11ShaderResourceView* backdrop = nullptr; // optional override of the PrepareBackdrop image, e.g.
                                                  // the finished base layer when drawing a Lens on top
    bool premultipliedSrgbOutput = false;     // true for a transparent DirectComposition swap chain written
                                              // through a non-sRGB view: outputs premultiplied sRGB values
    ID3D11RenderTargetView* plainTarget = nullptr; // optional second target of the same size that receives
                                              // the same glass WITHOUT the overlay, in the same pass. Use it
                                              // as the backdrop of a Lens, so the lens refracts the glass
                                              // but not the labels (those go in the lens's own overlay)
};

struct Rect
{
    int left, top, right, bottom; // same layout as Win32 RECT
};

class Renderer
{
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Compiles the shaders and creates the device objects. `shaderSource` replaces the embedded
    // HLSL (handy for tuning without rebuilding); pass nullptr to use the built-in shaders.
    HRESULT Initialize(ID3D11Device* device, const char* shaderSource = nullptr);
    void Shutdown(); // releases everything; also done by the destructor

    // Builds the blur chain from the backdrop. Call once per frame, before Draw, whenever the
    // backdrop changed. `frost` (0..1) widens the blur; `scale` is the DPI scale.
    HRESULT PrepareBackdrop(ID3D11DeviceContext* context, ID3D11ShaderResourceView* backdrop,
                            int width, int height, float frost = 0.4f, float scale = 1);

    // Draws the shapes. Shapes close enough to merge are grouped automatically (up to 8 per group).
    // Optionally reports the pixel rectangle covered by each group (glass plus shadow), which is
    // what changed in the target. Returns the number of groups drawn.
    int Draw(ID3D11DeviceContext* context, const DrawParams& params, const Shape* shapes, int count,
             const Material& material, Rect* outRects = nullptr, int maxRects = 0);

    // Utility: draws `source` over the whole target (no blending). The source is sampled at
    // uv * (scale x, scale y) + (offset x, offset y); pass nullptr for a plain stretch.
    void Blit(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target,
              int width, int height, const float uvScaleOffset[4] = nullptr);

    // The blur chain, for your own use (for example to measure how bright the backdrop is).
    // Level 1 is half resolution, each level halves again; Levels() is the deepest.
    // All levels are R8G8B8A8_UNORM_SRGB.
    static int Levels();
    ID3D11Texture2D* BlurLevel(int level) const;
    ID3D11ShaderResourceView* Blurred() const; // the fully frosted image (half resolution)

    const char* LastError() const; // message for the last failed call, or ""

private:
    struct Impl;
    Impl* m_;
};

} // namespace lg
