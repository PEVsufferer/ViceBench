# SPDX-License-Identifier: GPL-3.0-or-later
# End-to-end test: runs a copy of Run-ViceBench.bat (config pointed at temp files) against ViceBenchMockGame, an
# off-screen D3D12 window that plays loading -> letterboxed cutscene -> 30 FPS cutscene -> shader-compile hitches ->
# gameplay -> cutscene interruption -> gameplay. Checks the results, the gate decisions and the settings round trip,
# then deletes every temp file.
param(
    [Parameter(Mandatory)][string]$ViceBench,
    [Parameter(Mandatory)][string]$Mock,
    [Parameter(Mandatory)][string]$Bat
)
$ErrorActionPreference = 'Stop'
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("vicebench_e2e_" + [guid]::NewGuid().ToString('N'))
$failures = [System.Collections.Generic.List[string]]::new()
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what"; $failures.Add($what) }
}

try {
    New-Item -ItemType Directory -Path $tmp, "$tmp\cache" | Out-Null
    $settings = "$tmp\settings.ini"; $profile = "$tmp\bench-profile.ini"; $timeline = "$tmp\timeline.txt"; $out = "$tmp\results"
    $original = "[picture]`r`nquality=original`r`nvsync=false`r`n"
    [IO.File]::WriteAllText($settings, $original)
    [IO.File]::WriteAllText($profile, "[picture]`r`nquality=benchmark`r`nvsync=false`r`n")

    # The launcher with its config block pointed at the mock (everything else, DURATION_SEC=60 etc., as shipped).
    $set = @{
        BUILD_LABEL      = 'mock-e2e'
        GAME_EXE         = (Resolve-Path $Mock).Path
        GAME_ARGS        = "--timeline `"$timeline`" --settings `"$settings`" --profile `"$profile`" --cache-dir `"$tmp\cache`" --gameplay2 120"
        SETTINGS_FILE    = $settings
        SETTINGS_PROFILE = $profile
        OUT_DIR          = $out
        VICEBENCH_EXE    = (Resolve-Path $ViceBench).Path
    }
    $lines = foreach ($l in Get-Content $Bat) {
        if ($l -match '^set "(\w+)=' -and $set.ContainsKey($Matches[1])) { 'set "{0}={1}"' -f $Matches[1], $set[$Matches[1]] } else { $l }
    }
    $batCopy = "$tmp\Run-ViceBench.bat"
    # Watch the mock's cache folder instead of the real driver caches.
    $lines = $lines -replace '--out "%OUT_DIR%"', ('--out "%OUT_DIR%" --shader-cache-dir "' + "$tmp\cache" + '"')
    Set-Content -Path $batCopy -Value $lines -Encoding ascii

    Write-Host "running $batCopy"
    $env:VICEBENCH_NO_ELEVATE = '1'  # the test never raises a UAC prompt
    & cmd.exe /d /c "`"$batCopy`"" | ForEach-Object { Write-Host "  | $_" }
    $rc = $LASTEXITCODE
    Remove-Item Env:VICEBENCH_NO_ELEVATE

    Write-Host "checks"
    Check ($rc -eq 0) "launcher exit code 0 (got $rc)"
    foreach ($f in 'frametimes.csv', 'summary.json', 'report.txt', 'screenshot.png') { Check (Test-Path "$out\$f") "$f written" }
    $s = Get-Content "$out\summary.json" -Raw | ConvertFrom-Json
    Check ($s.status -eq 'OK') "status OK (got $($s.status))"
    Check ($s.label -eq 'mock-e2e') 'label recorded'
    Check ([double]$s.measured_s -ge 59.95) "measured 60 s (got $($s.measured_s))"
    Check ($s.avg_fps -gt 50 -and $s.avg_fps -lt 70) "avg FPS near the mock's 60 (got $($s.avg_fps))"
    Check ($s.low_1pct_fps -gt 0 -and $s.low_0_1pct_fps -gt 0 -and $s.low_0_1pct_fps -le $s.low_1pct_fps) '1% / 0.1% lows present'
    Check (-not ($s.flags -contains 'VSYNC_CAPPED')) 'not flagged VSYNC_CAPPED'
    $reasons = @($s.pauses | ForEach-Object reason)
    foreach ($r in 'loading_screen', 'letterbox_cutscene', 'cutscene_fps_cap') { Check ($reasons -contains $r) "pause seen: $r" }
    Check ($s.settings.locked -and $s.settings.restored) 'settings locked and restored'

    # Timeline from the mock, in seconds relative to ViceBench's t0.
    $phases = @(); $tl = @{}
    foreach ($l in Get-Content $timeline) {
        $p = $l -split ' '
        if ($p[0] -like 'settings_*') { $tl[$p[0]] = $p[1]; continue }
        $phases += [pscustomobject]@{ name = $p[0]; t = [double]$p[1] - [double]$s.t0_qpc_s }
    }
    Check ($tl['settings_readonly'] -eq '1') 'game saw the settings file read-only'
    Check ($tl['settings_profile_match'] -eq '1') 'game saw the benchmark profile'
    $start = @{}; foreach ($p in $phases) { $start[$p.name] = $p.t }
    Check ([double]$s.measure_start_s -ge $start['gameplay1'] + 4) "measuring starts after the shader-compile phase plus warmup (at $($s.measure_start_s), gameplay at $([math]::Round($start['gameplay1'],2)))"
    function PhaseAt([double]$t) { $n = 'before'; foreach ($p in $phases) { if ($t -ge $p.t) { $n = $p.name } }; $n }
    $bad = 0; $measured = 0
    foreach ($row in Import-Csv "$out\frametimes.csv") {
        if ($row.measured -ne '1') { continue }
        $measured++
        $t = [double]$row.time_s
        # 0.3 s tolerance: a cutscene is noticed on the next 4 Hz probe.
        if ((PhaseAt $t) -notlike 'gameplay*' -and (PhaseAt ($t - 0.3)) -notlike 'gameplay*') { $bad++ }
    }
    Check ($measured -gt 3000) "measured frames in the CSV ($measured)"
    Check ($bad -eq 0) "no measured frame outside gameplay ($bad found)"
    $inCut2 = @($s.pauses | Where-Object { $_.reason -eq 'letterbox_cutscene' -and $_.begin_s -ge $start['cutscene2'] - 0.5 -and $_.begin_s -le $start['cutscene2'] + 0.5 })
    Check ($inCut2.Count -eq 1) 'measurement paused for the interrupting cutscene'

    Add-Type -AssemblyName System.Drawing
    $img = [Drawing.Bitmap]::new("$out\screenshot.png")
    try {
        $sum = 0.0; $n = 0; $lo = 255; $hi = 0
        for ($y = 5; $y -lt $img.Height; $y += 37) { for ($x = 5; $x -lt $img.Width; $x += 37) {
            $c = $img.GetPixel($x, $y); $l = 0.299 * $c.R + 0.587 * $c.G + 0.114 * $c.B
            $sum += $l; $n++; $lo = [math]::Min($lo, $l); $hi = [math]::Max($hi, $l) } }
        Check ($img.Width -eq 1280 -and $img.Height -eq 720) "screenshot is the 1280x720 game window ($($img.Width)x$($img.Height))"
        Check (($sum / $n) -gt 20 -and ($hi - $lo) -gt 40) ("screenshot is not black (mean luma {0:N1}, range {1:N0})" -f ($sum / $n), ($hi - $lo))
    } finally { $img.Dispose() }

    Check ([IO.File]::ReadAllText($settings) -ceq $original) 'settings file restored byte for byte'
    Check (-not ((Get-Item $settings).Attributes -band [IO.FileAttributes]::ReadOnly)) 'settings file writable again'
    Check (-not (Test-Path "$settings.vicebench-backup") -and -not (Test-Path "$settings.vicebench-absent")) 'no backup left behind'
    Check (-not (Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Resolve-Path $Mock).Path })) 'mock game closed'
} finally {
    # Only the mock this test started could match this path.
    Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path -eq (Resolve-Path $Mock).Path } | Stop-Process -Force
    if (Test-Path $tmp) {
        Get-ChildItem $tmp -Recurse -File | ForEach-Object { $_.IsReadOnly = $false }
        Remove-Item $tmp -Recurse -Force
    }
}
Check (-not (Test-Path $tmp)) 'temp files deleted'
if ($failures.Count) { Write-Host "$($failures.Count) check(s) FAILED"; exit 1 }
Write-Host 'end-to-end test passed'
exit 0
