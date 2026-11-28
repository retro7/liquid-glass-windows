## What does this change? / เปลี่ยนอะไร

<!-- One change per pull request. Link the issue it fixes, e.g. "Fixes #12". -->

## Before and after / ก่อนและหลัง

<!-- For visual changes: --shot pictures, ideally with --bg 1 so they do not depend on your wallpaper.
     If you compared against a real Apple device, add the reference and say which device and OS. -->

## Performance / ประสิทธิภาพ

<!-- For rendering changes: --bench numbers before and after, and which GPU.
     LiquidGlass.exe --bench result.txt --frames 660 --size 1920x1080 -->

## Checklist

- [ ] Builds with `build.bat` with no new warnings
- [ ] Ran once with `--debug` and saw no new Direct3D messages (timestamp-query warnings are expected)
- [ ] Tested window mode
- [ ] Tested desktop mode (`--desktop`), or this change does not affect it
- [ ] No build output and no copyrighted pictures (app icons, game art, wallpapers) added
