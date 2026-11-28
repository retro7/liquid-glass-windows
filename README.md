# Liquid Glass for Windows

A native Windows recreation of the Liquid Glass material from iOS 26 / macOS 26, written in C++17 with
Win32, Direct3D 11 and Direct2D/DirectWrite. It comes as a **demo app** and as a **library** you can use
in your own programs: a C++ API for Direct3D 11 renderers, and a DLL with a C API for C#, Rust, Python
and anything else that can call C (see [Use it in your own program](#use-it-in-your-own-program)).

It is tuned against screen recordings of a real iPhone on iOS 27, and measured against them: see
[How close is it?](docs/FIDELITY.md).

[ภาษาไทย](README.th.md)

![Overview](screenshots/1-overview.png)

Two modes share one renderer:

- **Window mode**: the glass floats over a page the program draws itself.
- **Desktop mode**: a transparent, click-through, always-on-top overlay whose glass refracts the real
  desktop and the windows behind it.

| Selection lens on the tab bar | Lens squashed at the end of the bar | Light glass, Prism preset |
|---|---|---|
| ![Tab bar lens](screenshots/2-tab-bar-lens.png) | ![Lens at end](screenshots/3-lens-at-end.png) | ![Light prism](screenshots/4-light-prism.png) |

## Download and run

Grab `LiquidGlass.exe` from the [Releases](../../releases) page and run it. The same page has`nliquidglass.dll` and an SDK zip (headers, import and static libraries, C# bindings) for using the library. Desktop mode needs Windows 10
version 2004 or later; window mode runs on any Direct3D 11 GPU.

```powershell
.\LiquidGlass.exe            # window mode
.\LiquidGlass.exe --desktop  # glass over the real desktop
```

## Build

Needs Visual Studio 2022 or later with the "Desktop development with C++" workload.

```powershell
.\build.bat
```

`build.bat` finds Visual Studio with `vswhere`, so it works from any terminal. It writes to `build\`:

| File | What it is |
|---|---|
| `LiquidGlass.exe` | The demo app |
| `liquidglass.dll` + `liquidglass.lib` | The library as a DLL with the C API, and its import library |
| `liquidglass_static.lib` | The library as a static library (define `LG_STATIC`) |
| `minimal.exe` | The smallest C++ example |

CMake works too (`cmake -S . -B out` then `cmake --build out --config Release`), and is the easiest way to
use the library from your own CMake project:

```cmake
add_subdirectory(liquid-glass-windows)   # or FetchContent
target_link_libraries(your_app PRIVATE liquidglass::liquidglass)
```

## Use it in your own program

The library draws glass over a picture you give it. It does not need the demo; the demo is just one
program that uses it.

| You have... | Use | Start from |
|---|---|---|
| A Direct3D 11 renderer in C++ | `lib/include/liquidglass.h` (`lg::Renderer`) | [examples/cpp_minimal](examples/cpp_minimal/main.cpp) |
| C#, Rust, Python, Go... and a window | `liquidglass.dll`, `lg_host_*` in `lib/include/liquidglass_c.h` | [examples/csharp_winforms](examples/csharp_winforms) |
| Another language and your own Direct3D 11 device | `liquidglass.dll`, `lg_renderer_*` | `liquidglass_c.h` |

### C++ (Direct3D 11)

```cpp
#include "liquidglass.h"

lg::Renderer glass;
glass.Initialize(device);                                    // once

// every frame, after your scene is in the back buffer:
glass.PrepareBackdrop(context, sceneSrv, width, height, /*frost*/ 0.4f, /*dpi scale*/ 1.0f);

lg::Shape bar;                                               // one piece of glass, in pixels
bar.x = 450; bar.y = 500; bar.halfWidth = 260; bar.halfHeight = 32; bar.radius = 32;
bar.frost = 0.45f; bar.merge = 40;                           // flows into shapes closer than 40 px

lg::DrawParams p;
p.target = backBufferSrgbRtv; p.width = width; p.height = height;
glass.Draw(context, p, &bar, 1, lg::Material{});
```

- `sceneSrv` should be an `_SRGB` view of your scene (so it reads as linear colour) and the target an
  `_SRGB` render target view. The library blends the glass over whatever is in the target.
- `Shape` sets the geometry and the look of each piece (frost, tint, refraction, magnification,
  rim width, light or dark glass); `Material` holds what all pieces share. Every field has a default and is
  documented in the header.
- Pieces whose gap is smaller than `merge` are grouped and drawn as one liquid shape (up to 8 per group).
- `DrawParams::overlay` composites your text and icons on the glass. `Layer::Lens` draws a clear lens over
  glass you already drew, the way the tab bar's selection lifts off in iOS: it bends what is behind it
  (`backdrop`) and shows its own `overlay` mask undistorted on top. Give the base draw a `plainTarget` to
  get the glass without its labels in the same pass, and use that as the lens's backdrop.
- `Material::refractionModel` picks how the rim bends: the tuned `Profile` (default, closest to the recordings)
  or `Snell` (a physically based convex rim with `ior` and `thickness`). `lg::MaterialFor(lg::Look::Ios26)`
  gives an estimate of the iOS 26 look; the defaults are iOS 27.
- The renderer sets the pipeline state it needs and unbinds its resources when it returns; it does not
  restore your state.

### C# and other languages

Put `liquidglass.dll` next to your exe and copy
[examples/csharp_winforms/LiquidGlass.cs](examples/csharp_winforms/LiquidGlass.cs) into your project. The
host creates its own Direct3D device and draws into your window, so no graphics code is needed:

```csharp
var host = new LiquidGlass.Host(form.Handle);                 // discrete GPU by default
host.SetBackdrop(pixels, width, height, stride);             // any 32-bit BGRA image
var bar = LiquidGlass.Shape.Capsule(450, 500, 520, 64);
bar.Frost = 0.42f;
host.Render(new[] { bar }, null, LiquidGlass.Material.Default);   // call once per frame
```

Run the example with `dotnet run -c Release` in `examples/csharp_winforms` after `build.bat`. Other
languages call the same C functions; `liquidglass_c.h` documents them.

## Controls

| Action | Result |
|---|---|
| Press or drag on the bottom tab bar | The selection lifts off as a clear lens that follows the pointer; release to select (Regular, Clear, Tinted, Prism, Frosted) |
| Drag the round lens | Thick clear glass that stretches with velocity and flows into other glass it touches |
| Sliders in the Glass material panel | Refraction, bezel width, frost, dispersion, tint, live |
| `A` / moon / sun button | Glass appearance: automatic, dark, light |
| Chip button | Switch between the discrete and the integrated GPU without restarting (lit while on the discrete GPU) |
| Monitor / window button | Switch between window mode and desktop mode |
| Gear button | Show or hide the panel |
| Move the mouse | The rim highlight follows the pointer a little |

Window mode only: mouse wheel or drag the page to scroll, picture button to change background, drop an
image file on the window to use it as the background. Keys: `Space` pause, `D` appearance, `B` background,
`G` switch GPU, `H` panel, `O` desktop mode, `1`-`5` presets, `V` iOS 27 / iOS 26 look, `R` profile / Snell
refraction, `Esc` quit.

Desktop mode: clicks outside the glass go through to the windows behind. Quit with the X on the glass,
`Ctrl+Alt+G`, or the taskbar button.

## How it works

1. **Scene.** Window mode renders the background and the page (rasterised once by Direct2D) into a texture.
   Desktop mode copies the newest desktop image from the Desktop Duplication API instead.
2. **Blur.** Three levels of dual-Kawase blur give three softnesses: sharp, lightly blurred (half
   resolution) and fully frosted.
3. **Glass.** Each group of shapes is one quad. The pixel shader:
   - evaluates rounded boxes with superellipse corners as signed distance fields and merges them with a
     smooth minimum, which is what makes nearby pieces flow together like liquid;
   - refracts by pushing the sample point along the edge normal, hardest at the rim and fading out one
     bezel width in. At a strength near 2 the rim shows a mirror image of what lies just inside it, the
     signature look of the real material. Each colour channel is pushed by a different amount for the
     rainbow fringe;
   - mixes the tint in display (gamma) space like a translucent UI layer, then adds the rim light, the
     drop shadow and a glow under the pointer;
   - composites the UI layer (text and icons), which Direct2D redraws only when it changes.
4. **Lens.** While the tab bar or a slider is held, a second glass layer refracts the finished first layer,
   so the icons under it are really magnified. It uses a negative strength: the rim samples outward and
   pulls the surroundings in, so the bar's own edge reappears inside the lens as a second, smaller outline.
   The icon mask is read through the same refraction with eight samples across the spectrum, which colours
   exactly the part of each icon the lens covers and keeps the fringe soft.

**Automatic appearance.** The most blurred level is read back to the CPU at most 12 times a second without
stalling the GPU. Each piece of glass measures the brightness behind it and switches between light glass
with dark labels and dark glass with light labels, with a spring and hysteresis.

**Desktop mode.** A per-pixel transparent window (premultiplied-alpha swap chain via DirectComposition),
always on top and excluded from capture with `WDA_EXCLUDEFROMCAPTURE`, so the glass never sees itself.
It redraws only when something under the glass actually changed: the system's dirty rectangles say so
directly, and when they are mixed up with the overlay's own presents an occlusion query on the GPU counts
the pixels under the glass that differ from what is on screen.

Nothing is presented while nothing moves, in either mode.

## The tab bar

The bottom bar follows the tab bar of **iOS 27** (glass slider near More Clear), measured frame by frame from
dark-mode screen recordings of the App Store app. [docs/FIDELITY.md](docs/FIDELITY.md) has the numbers and what
still differs.

| Measured on the real bar | Used here |
|---|---|
| Size | 62 pt tall, 361 pt wide, 68.7 pt per item, 8 pt end padding (scaled 1.09x to 67.5 x 393 px) |
| Material in dark mode | Black behind it shows as a grey of about 24/255, and 29% of anything brighter shows through (fitted: 72% of a 0.124 grey mixed in display space); only a light blur |
| Edge light | A hairline on the outermost pixel that fades within about 2 pt, equally bright on the top and bottom edges, none on the round ends |
| Rim | A band about 10 pt wide shows a mirrored copy of what lies just inside it |
| Selected item | A darker 76 pt platter; icon and label in system blue |
| Press | The whole bar swells (7 pt each side, 3 pt top and bottom); the platter becomes a clear lens of about 97 x 73 pt |
| Drag | The lens follows the pointer; only the part of an icon under the lens turns blue |
| Lens | A soft pebble, taller than the bar. Its rim pulls the surroundings in, so under the lens the bar looks narrower: its edge steps inward right at the lens rim and runs straight across. The icon and label lie on the lens, a touch larger and never bent. Rainbow fringe on the rim only |
| Pushed past an end | The lens hangs about 10 pt past the end of the bar, then squashes (about 92 x 78 pt) |
| Release | The lens shrinks back to the platter in about 0.25 s, with no bounce |

## Performance

GPU time per frame from timestamp queries, average of 600 frames (`--bench`):

| GPU | 1920x1080 | 3840x2160 |
|---|---|---|
| Intel Iris Xe | 0.86 ms | 3.56 ms |
| NVIDIA RTX 3060 Laptop | 0.21 ms | 0.60 ms |

- Desktop mode on Iris Xe at 1920x1079: 0.55 ms per frame drawn.
- CPU time per frame: about 0.06 to 0.15 ms.
- Window mode uses the discrete GPU by default. Switch with the chip button or `G`, or start on the
  integrated GPU with `--gpu low`.
- Switching GPU rebuilds the device and everything on it; scroll position, lens, presets and slider values
  carry over. After a switch the process uses more memory (about 270 MB to about 500 MB on the machine it
  was measured on), most likely because both drivers stay loaded. It stays there after repeated switches.
- Desktop mode always runs on the GPU that drives the monitor, because Desktop Duplication requires it.

## Command line

| Option | Meaning |
|---|---|
| `--desktop` | Desktop mode, on the monitor the pointer is on |
| `--gpu low` | Start on the integrated GPU instead of the discrete one (window mode) |
| `--appearance 0/1/2` | Glass appearance: automatic, dark, light |
| `--tab 0-4` | Starting preset |
| `--wall <image>` | Background image (window mode); the default is your desktop wallpaper |
| `--bg 1` | Animated generated background instead of the wallpaper |
| `--shader <file.hlsl>` | Load the glass shaders from a file (`lib/src/liquidglass_shaders.hlsl`) instead of the copy built into the library, for tuning without rebuilding. `--demo-shader` does the same for the demo's own shaders |
| `--shot <file.png>` | Render without showing a window and save a picture. Combine with `--size WxH`, `--scale`, `--scroll`, `--lens <position>`, `--slens`, `--blob x,y`, `--panel 0/1`. With `--desktop` it composites over the real desktop |
| `--plain` | Only the tab bar over the background at 1:1, for comparing against a reference image, e.g. `--plain --wall frame.png --size 1206x900 --scale 3` |
| `--look 26` | Estimate of the iOS 26 look (no darkened edge, softer highlights, less frost); the default is iOS 27 |
| `--refraction snell` | Physically based rim (`--ior`, `--thickness` in bezel widths) instead of the tuned profile |
| `--tab-pos x,y[,w,h]`, `--no-tab-content` | Place and size the tab bar in pixels and leave out its icons, for comparisons with recordings |
| `--bench <file.txt>` | Measure GPU and CPU time per frame and write the result to a file |
| `--log`, `--ddalog`, `--exit-after <s>`, `--debug` | Diagnostics: frame statistics, per-frame capture metadata, quit after a delay, Direct3D debug layer |

## Limitations

- Desktop mode is excluded from capture, so it **does not appear in screenshots, screen recordings or
  screen sharing**. Use `--desktop --shot file.png` for a picture.
- In desktop mode the image under the glass is 1 to 2 frames behind; visible when dragging a window fast
  underneath.
- With a video playing under the glass, desktop mode redraws every frame for as long as the video changes.
- Desktop mode covers one monitor (the one under the pointer at start-up), does not support rotated
  displays, and DRM-protected content shows as black.
- The tab bar at rest is measured against the real thing in dark mode only ([numbers](docs/FIDELITY.md)); the
  lens is compared by eye. Light mode and the other pieces
  (top bar, panel, round lens) are tuned by eye.
- The tab icons are simple shapes drawn in code, not Apple's SF Symbols.
- Apple has not published its shaders, so this cannot be pixel-identical.

## Credits

- Rounded-box signed distance function: Inigo Quilez.
- The idea of a lens rim that compresses the backdrop hard at the edge was studied from
  [arya3d/liquid-glass-webgpu](https://github.com/arya3d/liquid-glass-webgpu) (MIT). No code was copied;
  this project uses a different model (displacement along the edge normal rather than towards the centre).
- Liquid Glass is a design by Apple. This is an independent recreation for learning, not affiliated with
  or endorsed by Apple.

## Contributing

Bug reports, comparisons against real Apple devices, performance numbers from other GPUs and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for how to build, test and report, and [Discussions](../../discussions) for questions.

## License

[MIT](LICENSE)
