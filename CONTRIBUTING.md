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

Everything is written to `build\`: the demo `LiquidGlass.exe`, the library (`liquidglass.dll`, `liquidglass.lib`,
`liquidglass_static.lib`) and the `minimal.exe` example. CMake builds the same targets. The C# example
builds with `dotnet build` in `examples/csharp_winforms` once `liquidglass.dll` exists.

## Project layout

| File | What is in it |
|---|---|
| `lib/include/liquidglass.h` | The C++ API (`lg::Renderer`, `lg::Shape`, `lg::Material`) |
| `lib/include/liquidglass_c.h` | The C API exported from `liquidglass.dll`, including the window host |
| `lib/src/liquidglass.cpp` | Blur chain, shape grouping, the glass draw |
| `lib/src/liquidglass_c.cpp` | C wrappers and the window host (`lg_host_*`) |
| `lib/src/liquidglass_shaders.hlsl` | All glass and blur shaders, embedded into the library as a raw string |
| `demo/main.cpp` | The demo app: window, Direct2D UI, layout, input, springs, desktop capture, GPU switch |
| `demo/demo_shaders.hlsl` | The demo's own shaders: page/wallpaper scene and desktop change detection |
| `examples/` | The smallest C++ program, and a C# WinForms program using the DLL |
| `build.bat`, `CMakeLists.txt` | Two ways to build the same things |
| `tools/fidelity/`, `reference/cases.json` | Comparison with screen recordings of the real thing ([docs/FIDELITY.md](docs/FIDELITY.md)) |

Changes to how the glass looks belong in the library, so every program gets them. A change to the
library's public headers is an API change: keep `lg::Shape` / `lg_shape` and `lg::Material` /
`lg_material` in the same order (the C API relies on it, and `static_assert`s check it), and say so in
the pull request.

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

**Tuning shaders without rebuilding.** `--shader lib\src\liquidglass_shaders.hlsl` loads the glass shaders
from the file instead of the copy built into the library (`--demo-shader demo\demo_shaders.hlsl` does the
same for the demo's own shaders).

**The glass must not change by accident.** If your change is not meant to alter the picture (a refactor,
a new API), render the same states before and after with `--shot` and check that the images are identical.

**Against the real thing.** If you have a screen recording of a real device, `tools\fidelity\compare.ps1` rebuilds
the backdrop hidden behind the real tab bar, renders ours over it and reports how far apart they are (see
[docs/FIDELITY.md](docs/FIDELITY.md)). Include its numbers before and after when you change how the glass looks,
and say which iOS version and glass setting your recording was made with. Never commit the recordings or
frames from them: list your files in `reference\videos.local.json`, which Git ignores.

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
