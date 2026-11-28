# Liquid Glass for Windows

A native Windows recreation of the Liquid Glass material from iOS 26 / macOS 26, written in C++17 with
Win32, Direct3D 11 and Direct2D/DirectWrite. One self-contained exe, no dependencies: the HLSL shaders
are embedded and compiled at start-up.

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

Grab `LiquidGlass.exe` from the [Releases](../../releases) page and run it. Desktop mode needs Windows 10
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

The result is `build\LiquidGlass.exe`. `build.bat` finds Visual Studio with `vswhere`, so it works from any
terminal.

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
`G` switch GPU, `H` panel, `O` desktop mode, `1`-`5` presets, `Esc` quit.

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

The bottom bar follows the iOS 26 tab bar, measured frame by frame from a dark-mode screen recording of the
App Store app.

| Measured on the real bar | Used here |
|---|---|
| Size | 59 pt tall, 68.7 pt per item, 8 pt end padding (scaled 1.09x to 64 px tall) |
| Material in dark mode | About 80% of #1C1C1E over the backdrop, only a light blur, a very faint rim line |
| Rim | A band about 10 pt wide shows a mirrored copy of what lies just inside it |
| Selected item | A darker 76 pt platter; icon and label in system blue |
| Press | The whole bar swells (7 pt each side, 3 pt top and bottom); the platter becomes a clear lens of about 100 x 69 pt |
| Drag | The lens follows the pointer; only the part of an icon under the lens turns blue |
| Lens | A soft pebble, taller than the bar, magnified in the middle; its rim pulls the surroundings in, so the bar's end shows again inside it; rainbow on the rim only |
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
| `--shader <file.hlsl>` | Load the shaders from a file instead of the embedded copy, for tuning without rebuilding |
| `--shot <file.png>` | Render without showing a window and save a picture. Combine with `--size WxH`, `--scale`, `--scroll`, `--lens <position>`, `--slens`, `--blob x,y`, `--panel 0/1`. With `--desktop` it composites over the real desktop |
| `--plain` | Only the tab bar over the background at 1:1, for comparing against a reference image, e.g. `--plain --wall frame.png --size 1206x900 --scale 3` |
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
- The tab bar was compared against the real thing in dark mode only. Light mode and the other pieces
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
