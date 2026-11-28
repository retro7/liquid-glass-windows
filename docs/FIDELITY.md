# How close is it? Measured against the real thing

Apple has not published how Liquid Glass is rendered or any of its constants. The only way to know how close
this recreation is, is to compare it with recordings of a real iPhone. This page describes how that is done,
the current numbers, what was tuned with them, and where it still differs. The tool is in
[`tools/fidelity`](../tools/fidelity) and anyone can run it with their own recordings.

## What the reference is

| | |
|---|---|
| Device | iPhone with a 402 x 874 pt display at 3x (1206 x 2622 px) |
| System | **iOS 27.x** |
| Glass setting | Liquid Glass slider **near the "More Clear" end** |
| Appearance | Dark |
| App | App Store, Arcade tab, tab bar at rest while the page scrolls |
| Format | HDR (PQ, BT.2020) screen recording, converted to sRGB with the interface white at 203 nits |

The recordings are not part of this repository. Every number below is about this setting only. Apple changed
the material between iOS 26 and iOS 27 (WWDC26: more diffusion, a darkened edge, brighter highlights) and lets
users move it between clear and tinted, so a reference without its version and setting is not meaningful.

## Method

1. **Rebuild what is behind the glass.** The real bar hides part of the page. Because the page scrolls, the
   hidden part is visible above the bar in another frame. The tool searches the frames within 7 seconds for
   the vertical shift that lines the page up again (mean luma error 0.03 to 0.11 out of 255 for the cases
   below) and copies the hidden rows back. Cases where the hidden part never shows (the end of the page) are
   rejected automatically.
2. **Render ours over the same backdrop**, at the same place and size as the real bar, at the recording's
   scale, without our own icons and labels (`LiquidGlass.exe --plain --no-tab-content --tab-pos ...`).
3. **Measure three regions.** Icons, labels and the selected item's platter are left out, since the demo
   draws different ones.
   - **rim**: inside the bar, within 12 pt of its edge, where the refraction and the edge light are;
   - **body**: the rest of the bar (blur, tint);
   - **ring**: 15 pt around the outside (shadow, outline).

   For each: MAE (mean absolute difference per channel, 0 to 255), bias (mean luma of ours minus real;
   positive means ours is brighter) and SSIM on luma (1 means identical structure).

## Results

8 moments of the recording were used for tuning. 6 other moments, not used for tuning, check the result.

| | Rim MAE | Rim SSIM | Body MAE | Body bias | Body SSIM |
|---|---|---|---|---|---|
| Before tuning, tuning moments | 11.93 | 0.801 | 3.68 | -2.07 | 0.951 |
| **After tuning, tuning moments** | **8.33** | **0.868** | **2.80** | -0.77 | **0.970** |
| Before tuning, held-out moments | 11.29 | 0.815 | 3.72 | -2.34 | 0.949 |
| **After tuning, held-out moments** | **8.00** | **0.877** | **2.87** | -1.03 | **0.968** |

The ring is not listed: the page behind the bar is black there, so no shadow can be seen in either image (MAE
about 0.6).

### Refraction models (after tuning, tuning moments)

| Variant | Rim MAE | Rim SSIM |
|---|---|---|
| **profile** (default) | **8.33** | **0.868** |
| snell (thickness 1.8) | 11.08 | 0.785 |
| ios26-estimate | 8.38 | 0.865 |

Before tuning, Snell was also tried with a glass thickness of 0.8, 1.2, 2.6 and 3.6 bezel widths and with an
index of 1.3. Every one scored worse than the profile, with a rim SSIM between 0.752 and 0.754.

## What was tuned, and why

| What | Before | After | Evidence |
|---|---|---|---|
| Bar size | 58.7 pt tall | **62 pt** tall (361 pt wide, as before) | The real bar measures 186 x 1083 px |
| Glass colour of dark glass | grey 0.110 | **grey 0.124** (sRGB) | Fitting the real glass against its backdrop over 16 px blocks: black shows as about 24/255, and 29 % of anything brighter shows through. Ours let 22 % through |
| Tint of the Regular preset | 0.82 | **0.72** | Same fit; swept 0.68 to 0.82 together with the colour |
| Frost of the Regular preset | 0.42 | **0.32** | Swept 0.12 to 0.42; body SSIM best near 0.32 |
| Edge light | Line 2 to 3 px inside the edge, 5 px wide, strongest towards the upper left, also on the round ends | **On the outermost pixel, fading within about 2 pt, equally bright on top and bottom, none where the edge runs along the light** | Luma profiles across the real edges at several places; swept width, strength, sheen and direction |
| Inner sheen | as before | 30 % of before | Same sweep |
| Rim width and strength | 11 px, 1.0 | unchanged | Swept 11 to 18 px and 0.9 to 1.2: the values tuned earlier by eye were already the best |
| Edge darkening | 0.08 | unchanged | No measurable effect on this black page |

The tuned values are the defaults of `lg::Material` and of the demo's Regular preset.

## What the numbers say

- **The tuned profile matches the real rim better than Snell's law.** The real bar shows a wide band along its
  rim with a mirrored copy of the content just inside it. The profile model reproduces it. A convex rim
  following Snell's law bends the light only in a thin strip at the very edge and never produces that band,
  at any thickness tried. So the profile stays the default, and Snell remains an option
  (`Material::refractionModel`). This does not prove how Apple renders it, only that a simple convex lens is
  not it.
- **The glass is a little clearer than a plain mix of colour suggests.** Over black the real glass shows a dark
  grey, while bright content shows through at about 29 %. A lighter glass colour at a lower tint reproduces
  both.
- **The real edge light is a hairline on both horizontal edges.** It is brightest on the very last pixel and
  absent on the round ends at mid height, which fits two opposite highlights on a vertical axis.

## Where it still differs

| What | Real (iOS 27, near More Clear) | Ours | Tried |
|---|---|---|---|
| Round ends | The whole end acts like a lens: content under it (an app icon) is magnified and stretched towards the edge | Only the rim band bends | Widening the rim with the edge's curvature made every number worse, so it was not kept |
| Rim band brightness | Reference | About 2.6 levels darker on average (rim bias) | Stronger sheen or edge light made the rim worse overall |
| The selection lens | Reference | Compared by eye only | The lens appears only in a recording where the page does not scroll, so the backdrop under it cannot be rebuilt |
| Light mode, other controls | Reference | Tuned by eye | No light-mode recording of the bar at rest yet |

A recording where the lens is dragged over a plain area (for example near the end of a page, where everything
under the bar is one colour) would let the lens be measured too, without rebuilding anything. A light-mode
recording of a scrolling page would do the same for light glass.

## Running it

```powershell
.\build.bat
tools\fidelity\compare.ps1 -FFmpeg C:\path\to\ffmpeg.exe
```

List your recordings in `reference\videos.local.json` (ignored by Git), for example
`{ "scroll": "C:\\Users\\you\\Videos\\recording.mp4" }`, and describe the cases, the bar's position in the
frame and the variants to try in [`reference/cases.json`](../reference/cases.json). A variant is just extra
command line options for `LiquidGlass.exe`. For tuning these help: `--glass refraction,bezel,frost,dispersion,tint`,
`--dark-tint`, `--edge`, `--specular`, `--saturation`, `--falloff`, `--bar-rim`, `--refraction snell`,
`--thickness`, `--ior`, `--look 26`, and `--shader <file>` to try a changed shader.

ffmpeg needs the `zscale` filter (zimg), which full builds include. Results go to `build\fidelity\`:
`report.md`, `results.json`, and for every case the real frame, the rebuilt backdrop, our render, a heat map
(red: ours brighter, blue: ours darker) and the regions used. `Tools.ToneFit` in
[`Fidelity.cs`](../tools/fidelity/Fidelity.cs) fits the glass's brightness against the backdrop, as used above.

## Limits of this comparison

- One app, one appearance, one glass setting, and only the bar at rest.
- The held-out moments come from the same recording, so they check against over-fitting to particular
  frames, not to this recording.
- The HDR to sRGB conversion assumes the interface white is 203 nits (the usual reference white). A different
  mapping would shift both images' brightness equally, so the comparison between variants would not change.
- iOS draws a scroll edge effect under the tab bar. If it changes the backdrop the glass sees, the rebuilt
  backdrop does not include it. On the black page used here it is not visible.
- Numbers from other projects (mostly measured in the iOS Simulator) are not used here. Only the recordings
  count.
