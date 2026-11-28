# Liquid Glass for Windows - compares the renderer with screen recordings of the real thing.
#
# For each case in reference/cases.json:
#   1. takes the frame at the given time from the recording (tone-mapped from HDR to sRGB),
#   2. rebuilds what was BEHIND the real tab bar: the page scrolls, so the same content is visible
#      above the bar in another frame; the best match is found and shifted into place,
#   3. renders our glass over that backdrop at the same place and size (LiquidGlass.exe --plain),
#      once per variant (profile, snell, ...),
#   4. measures the difference inside three regions: the rim band, the body, and a ring outside.
#      Icons and labels are left out (the demo draws different ones).
#
# Usage (from the repository root, after build.bat):
#   tools\fidelity\compare.ps1 -FFmpeg C:\path\to\ffmpeg.exe
# The recordings are not part of the repository. List your own in reference\videos.local.json:
#   { "scroll": "C:\\Users\\you\\Videos\\recording.mp4" }
# ffmpeg needs the zscale filter (zimg), as the usual full builds have.
# Everything is written to build\fidelity\ (not committed): real and reconstructed frames, our
# renders, heat maps (red = ours brighter, blue = ours darker), report.md and results.json.

param(
    [string]$FFmpeg = "ffmpeg",
    [string]$Cases = "",
    [string]$Videos = "",
    [string]$Exe = "",
    [string]$Out = "",
    [string[]]$Variants = @(),
    [string[]]$Only = @(),
    [switch]$Refresh
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
if (-not $Cases) { $Cases = "$root\reference\cases.json" }
if (-not $Videos) { $Videos = "$root\reference\videos.local.json" }
if (-not $Exe) { $Exe = "$root\build\LiquidGlass.exe" }
if (-not $Out) { $Out = "$root\build\fidelity" }
foreach ($p in $Cases, $Videos, $Exe) { if (-not (Test-Path $p)) { throw "not found: $p" } }
if (-not (Get-Command $FFmpeg -ErrorAction SilentlyContinue)) { throw "ffmpeg not found: $FFmpeg (pass -FFmpeg)" }
$FFmpeg = (Get-Command $FFmpeg).Source

Add-Type -ReferencedAssemblies System.Drawing -Path "$PSScriptRoot\Fidelity.cs"
$cfg = Get-Content $Cases -Raw | ConvertFrom-Json
$vids = Get-Content $Videos -Raw | ConvertFrom-Json
$inv = [Globalization.CultureInfo]::InvariantCulture
if (-not $Variants.Count) { $Variants = @($cfg.variants.PSObject.Properties.Name) }
New-Item -ItemType Directory -Force $Out | Out-Null
$W = [int]$cfg.frame.w; $H = [int]$cfg.frame.h

$results = @()
$skipped = @()
foreach ($c in $cfg.cases) {
    if ($Only.Count -and $Only -notcontains $c.id) { continue }
    $bar = $cfg.bars.($c.bar)
    $bx, $by, $bw, $bh = [int]$bar.rect[0], [int]$bar.rect[1], [int]$bar.rect[2], [int]$bar.rect[3]
    $y0 = $by - 150                                   # the crop that is compared: bar plus margin, to the bottom
    $dir = "$Out\$($c.id)"; New-Item -ItemType Directory -Force $dir | Out-Null
    $video = $vids.($c.video)
    if (-not $video -or -not (Test-Path $video)) { Write-Warning "$($c.id): recording '$($c.video)' not listed in $Videos"; continue }

    $realPath = "$dir\real.png"; $backPath = "$dir\backdrop.png"; $regInfo = $null
    if ($Refresh -or -not (Test-Path $realPath) -or -not (Test-Path $backPath)) {
        Write-Host "$($c.id): extracting frame at $($c.time) s and searching for the hidden backdrop..."
        $target = [LgFidelity.Tools]::ExtractFrame($FFmpeg, $video, [double]$c.time, $cfg.tonemap, $W, $H)
        # rows of the target that the glass covers (with its shadow) must be visible elsewhere
        $needY0 = $by - 100; $cleanY0 = 330; $cleanY1 = $by - 60
        $reg = [LgFidelity.Tools]::FindSource($FFmpeg, $video, $target, [double]$c.time - $c.search, [double]$c.time + $c.search,
                                              6.0, $cfg.tonemap, $by - 760, $by - 80, $needY0, $cleanY0, $cleanY1)
        $recon = [LgFidelity.Tools]::Reconstruct($target, $reg, $needY0)
        $target.Crop(0, $y0, $W, $H - $y0).Save($realPath)
        $recon.Crop(0, $y0, $W, $H - $y0).Save($backPath)
        $regInfo = [ordered]@{ sourceTime = [math]::Round($reg.Time, 3); shift = $reg.Shift; error = [math]::Round($reg.Error, 2) }
        $regInfo | ConvertTo-Json | Set-Content "$dir\registration.json"
    } else { $regInfo = Get-Content "$dir\registration.json" -Raw | ConvertFrom-Json }
    Write-Host ("{0}: backdrop from t={1}s, shifted {2} px, match error {3}" -f $c.id, $regInfo.sourceTime, $regInfo.shift, $regInfo.error)
    if ([double]$regInfo.error -gt [double]$cfg.maxRegistrationError) {
        # the content behind the bar never showed anywhere else (for example at the end of the page)
        Write-Warning "$($c.id): skipped, the hidden backdrop could not be found (match error $($regInfo.error))"
        $skipped += $c.id
        continue
    }

    $exclude = New-Object 'System.Collections.Generic.List[int]'
    foreach ($e in $bar.exclude) { $exclude.Add([int]$e[0]); $exclude.Add([int]$e[1] - $y0); $exclude.Add([int]$e[2]); $exclude.Add([int]$e[3]) }
    $real = [LgFidelity.Img]::Load($realPath)
    foreach ($v in $Variants) {
        $ours = "$dir\ours_$v.png"; Remove-Item $ours, "$ours.err.txt" -ErrorAction SilentlyContinue
        $tabPos = [string]::Format($inv, "{0},{1},{2},{3}", $bx + $bw / 2.0, $by - $y0 + $bh / 2.0, $bw, $bh)
        $a = @("--shot", $ours, "--plain", "--panel", "0", "--wall", $backPath, "--size", "${W}x$($H - $y0)",
               "--scale", [string]::Format($inv, "{0}", $cfg.scale), "--no-tab-content", "--tab-pos", $tabPos) +
             @($bar.args) + @($cfg.variants.$v)
        Start-Process -FilePath $Exe -ArgumentList $a -Wait -NoNewWindow
        if (-not (Test-Path $ours)) { Write-Warning "$($c.id) / ${v}: render failed"; continue }
        $json = [LgFidelity.Tools]::Compare($real, [LgFidelity.Img]::Load($ours), $bx, $by - $y0, $bw, $bh,
                                            [float]$bar.rimWidth, [float]$bar.ringWidth, $exclude.ToArray(),
                                            "$dir\diff_$v.png", "$dir\regions.png")
        [LgFidelity.Tools]::Stack(@($realPath, $ours, "$dir\diff_$v.png"), "$dir\side_$v.png")
        $m = $json | ConvertFrom-Json
        $results += [pscustomobject]@{ case = $c.id; variant = $v; rim = $m.rim; body = $m.body; ring = $m.ring }
        Write-Host ("  {0,-16} rim MAE {1,6:0.00} bias {2,6:0.00} SSIM {3:0.000} | body MAE {4,6:0.00} bias {5,6:0.00} SSIM {6:0.000}" -f `
                    $v, $m.rim.mae, $m.rim.bias, $m.rim.ssim, $m.body.mae, $m.body.bias, $m.body.ssim)
    }
}

# ---------------------------------------------------------------- report
$results | ConvertTo-Json -Depth 5 | Set-Content "$Out\results.json"
$md = New-Object System.Text.StringBuilder
[void]$md.AppendLine("# Fidelity report")
[void]$md.AppendLine("")
[void]$md.AppendLine("Generated $(Get-Date -Format 'yyyy-MM-dd HH:mm') by tools/fidelity/compare.ps1.")
foreach ($p in $cfg.recordings.PSObject.Properties) {
    $r = $p.Value
    [void]$md.AppendLine("Recording ``$($p.Name)``: $($r.what); iOS $($r.ios), $($r.glass), $($r.appearance) appearance, $($r.display).")
}
[void]$md.AppendLine("")
if ($skipped.Count) { [void]$md.AppendLine("Skipped (backdrop not recoverable): $($skipped -join ', ')."); [void]$md.AppendLine("") }
[void]$md.AppendLine("MAE: mean absolute difference per channel, 0-255 sRGB. Bias: mean luma of ours minus real (positive = ours brighter). SSIM: structural similarity of luma, 1 = identical.")
[void]$md.AppendLine("")
[void]$md.AppendLine("## Average over all cases")
[void]$md.AppendLine("")
[void]$md.AppendLine("| Variant | Rim MAE | Rim bias | Rim SSIM | Body MAE | Body bias | Body SSIM | Ring MAE | Ring bias |")
[void]$md.AppendLine("|---|---|---|---|---|---|---|---|---|")
foreach ($v in $Variants) {
    $rs = @($results | Where-Object { $_.variant -eq $v }); if (-not $rs.Count) { continue }
    function Avg($sel) { ($rs | ForEach-Object $sel | Measure-Object -Average).Average }
    [void]$md.AppendLine([string]::Format($inv, "| {0} | {1:0.00} | {2:+0.00;-0.00} | {3:0.000} | {4:0.00} | {5:+0.00;-0.00} | {6:0.000} | {7:0.00} | {8:+0.00;-0.00} |", $v,
        (Avg { $_.rim.mae }), (Avg { $_.rim.bias }), (Avg { $_.rim.ssim }), (Avg { $_.body.mae }), (Avg { $_.body.bias }), (Avg { $_.body.ssim }),
        (Avg { $_.ring.mae }), (Avg { $_.ring.bias })))
}
[void]$md.AppendLine("")
[void]$md.AppendLine("## Per case")
[void]$md.AppendLine("")
[void]$md.AppendLine("| Case | Variant | Rim MAE | Rim SSIM | Body MAE | Body SSIM | Ring MAE |")
[void]$md.AppendLine("|---|---|---|---|---|---|---|")
foreach ($r in $results) {
    [void]$md.AppendLine([string]::Format($inv, "| {0} | {1} | {2:0.00} | {3:0.000} | {4:0.00} | {5:0.000} | {6:0.00} |", $r.case, $r.variant,
        $r.rim.mae, $r.rim.ssim, $r.body.mae, $r.body.ssim, $r.ring.mae))
}
[IO.File]::WriteAllText("$Out\report.md", $md.ToString(), (New-Object Text.UTF8Encoding($false)))
Write-Host "report: $Out\report.md"
