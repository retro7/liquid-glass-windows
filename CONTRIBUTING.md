# Contributing

Thanks for helping! Bug reports, look-and-feel comparisons against real Apple devices, performance numbers
from other GPUs and pull requests are all welcome. Issues and discussions can be written in English or Thai.

ยินดีรับทั้งการรายงานปัญหา การเทียบหน้าตากับอุปกรณ์ Apple จริง ผลวัดประสิทธิภาพจาก GPU รุ่นอื่น และ Pull Request
เขียน Issue หรือ Discussion เป็นภาษาไทยหรืออังกฤษก็ได้

## Where to post

- **Something is broken** (crash, wrong picture, high GPU use): open a [bug report](../../issues/new/choose).
- **Something does not look like the real Liquid Glass**: open a "Doesn't look like the original" issue and
  attach a reference picture or screen recording from an Apple device. Side-by-side comparisons are the most
  useful thing you can send.
- **An idea or a new feature**: open a feature request.
- **Questions, show-and-tell, general chat**: use [Discussions](../../discussions).

## Building

You need Visual Studio 2022 or later with the "Desktop development with C++" workload. Then:

```powershell
.\build.bat
```

The exe is written to `build\LiquidGlass.exe`. There is no other dependency.

## Project layout

| File | What is in it |
|---|---|
| `main.cpp` | Window, Direct3D 11 / Direct2D setup, layout, input, springs, desktop capture, GPU switch |
| `shaders.hlsl` | All shaders: scene, blur, glass, desktop change detection |
| `app.rc` | Embeds `shaders.hlsl` into the exe |
| `build.bat` | Finds Visual Studio with `vswhere` and builds a release exe |

## Testing your change

The program can render and measure itself without opening a window, so changes can be checked the same way
on every machine.

**Pictures.** Compare before and after with `--shot`:

```powershell
.\build\LiquidGlass.exe --shot before.png --size 1600x1000 --bg 1 --scroll 330 --lens 2
```

Useful options: `--appearance 0/1/2`, `--tab 0-4`, `--lens <position>` (holds the tab-bar lens up at a
position, 0 = first item), `--slens <slider>`, `--blob x,y`, `--scale`, `--gpu low`. Use `--bg 1` (generated
background) so your pictures do not depend on your wallpaper.

**Tuning shaders without rebuilding.** `--shader shaders.hlsl` loads the shaders from the file instead of
the copy embedded in the exe.

**Performance.** `--bench result.txt` renders 120 frames (or `--frames N`) and writes GPU and CPU time per
frame. Please include the numbers before and after for changes that touch rendering:

```powershell
.\build\LiquidGlass.exe --bench result.txt --frames 660 --size 1920x1080
```

**Direct3D errors.** Add `--debug` to a `--shot` run to enable the Direct3D debug layer; messages go to
`<file>.d3d.txt` next to the picture. Warnings about timestamp queries are expected; anything else is worth
fixing. The debug layer needs the Windows "Graphics Tools" optional feature.

**Desktop mode.** The overlay is excluded from screen capture, so normal screenshots will not show it.
Use `--desktop --shot file.png` for a picture composited over the real desktop, and
`--desktop --exit-after 6 --log stats.txt` to count frames drawn while idle.

## Pull requests

- Keep each pull request to one change, and describe what it looks like before and after.
- Attach `--shot` pictures for visual changes and `--bench` numbers for rendering changes.
- Build with no new compiler warnings and run once with `--debug`.
- Match the existing style: C++17, 4-space indentation, no external libraries.
- If you compared against a real device, say which device, OS version and app.
- Do not commit build output, and do not add screenshots that contain other people's copyrighted
  content (app icons, game art, wallpapers). Use `--bg 1` for pictures.

By contributing you agree that your contribution is released under the project's [MIT License](LICENSE).
