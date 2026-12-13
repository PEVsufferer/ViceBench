# ViceBench

An external frame-time benchmarker for Windows games. Nothing is injected into the game: ViceBench launches it,
reads its present timing from outside, waits for real gameplay, measures a fixed stretch of it and closes the game.

Each run writes four files to the output folder:

| File | Contents |
|------|----------|
| `frametimes.csv` | every frame: `frame,time_s,frametime_ms,measured` (measured = 1 inside the benchmark window) |
| `summary.json` | Avg FPS, 1% low, 0.1% low, frame-time percentiles, pauses, flags, settings state |
| `report.txt` | the same in plain text |
| `screenshot.png` | the game window, captured `SCREENSHOT_AT` seconds into the measurement |

## One-click run

1. Edit the `SET` block at the top of `Run-ViceBench.bat` (`BUILD_LABEL`, `GAME_EXE`, `GAME_ARGS`, `SETTINGS_FILE`,
   `SETTINGS_PROFILE`, `DURATION_SEC`, `WARMUP_SEC`, `SCREENSHOT_AT`, `TIMEOUT_SEC`, `OUT_DIR`, `VICEBENCH_EXE`).
2. Double-click it. It asks once for administrator rights (needed for ETW), runs the benchmark, closes the game and
   exits without pausing. The exit code is ViceBench's: 0 OK, 1 incomplete run, 2 bad arguments, 3 setup failure.

Set `VICEBENCH_NO_ELEVATE=1` to skip the UAC prompt. Frame times then come from window capture (see below).

## How it measures

- **Frame times (ETW).** A real-time ETW session on `Microsoft-Windows-DXGI` records `Present` events
  (IDs 42 and 55) for the game's processes. D3D12 games present through DXGI swap chains, so their presents arrive
  through this provider too. The `Microsoft-Windows-D3D12` provider has no present events of its own.
  Timestamps are raw QPC. Avg FPS is frames / time; the 1% and 0.1% lows are the FPS of the mean of the slowest
  1% / 0.1% of frames.
- **Without administrator rights** ViceBench uses `Windows.Graphics.Capture` frame-arrival times instead
  (`frame_source: wgc_frame_arrival`, flag `ETW_UNAVAILABLE`). These are compositor times. They match the average
  well but smooth or add jitter to individual frames, so use ETW for 1% / 0.1% lows you want to compare.
- **Screenshot and luma probe.** The game window is captured with `Windows.Graphics.Capture` even when it is in the
  background or off-screen. A minimised window is restored with `SW_SHOWNOACTIVATE`, so it never takes focus.
  Four times a second a 160x90 luma grid is sampled to detect loading screens and cutscenes.
- **Gate.** Measurement pauses during:
  - frozen frames (loading screens);
  - black bars top and bottom, each over 8% of the height (cinematic letterboxing);
  - a locked 29.5-30.5 FPS with no static HUD in the screen corners (cutscene caps);
  - no frames at all.
  It starts only after `WARMUP_SEC` seconds without any of these, during which frame jitter (p99 - p50) stays under
  10 ms, no frame takes over 50 ms, and nothing is written to the shader caches. The caches are
  `%LOCALAPPDATA%\NVIDIA\DXCache`, `AMD\DxCache`, `AMD\DxcCache`, `D3DSCache` and `Intel\ShaderCache`; add more
  with `--shader-cache-dir`. Every pause is listed in `summary.json`.
- **Settings lock.** With `--settings-file`, the file is backed up to `<file>.vicebench-backup`, replaced by
  `--settings-profile` (if given) and made read-only for the run. Afterwards it is restored byte for byte, also on
  Ctrl+C. A backup left by a crashed run is restored at the next start.
- **Flags.** `VSYNC_CAPPED` when the frame-time standard deviation is under 0.05 ms (frame rate pinned to a cap).
  `SHORT_RUN` when less than the full duration was measured. Also `NO_FRAMES`, `ETW_UNAVAILABLE`, `TIMEOUT`,
  `NO_WINDOW` and `GAME_EXITED`.

## Command line

```
ViceBench.exe --game-exe <exe> --out <dir> [--game-args <text> | --game-args-env <VAR>] [--label <name>]
              [--settings-file <file> [--settings-profile <file>]] [--duration 60] [--warmup 5]
              [--screenshot-at 30] [--timeout 300] [--shader-cache-dir <dir>]... [--process-name <exe name>]
              [--frame-source auto|etw|wgc]
```

`--process-name` covers launchers whose game runs as a different process. ViceBench also follows child processes
of the launched exe.

## Building

Visual Studio 2026 (MSVC, C++20) and CMake 3.21 or later:

```
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
cd build && ctest -C Release --output-on-failure
```

The build uses `/W4 /WX`. `ctest` runs the unit tests and an end-to-end test. That test drives `Run-ViceBench.bat`
against `ViceBenchMockGame`, an off-screen D3D12 window that plays this sequence:

1. a loading screen;
2. a letterboxed cutscene;
3. a 30 FPS cutscene;
4. shader-compile hitches;
5. gameplay, interrupted by another cutscene.

The test checks the gate, the screenshot and the settings round trip. `package_release.ps1` builds
`dist/ViceBench-v<version>-win64.zip` and `SHA256SUMS.txt`.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
