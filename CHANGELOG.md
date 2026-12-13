# Changelog

## v1.0.0

First release.

- External frame-time benchmark: ETW DXGI present tracing per process, with a Windows.Graphics.Capture fallback.
- Avg FPS, 1% low, 0.1% low, frame-time percentiles; `frametimes.csv`, `summary.json`, `report.txt`, `screenshot.png`.
- Gate that pauses on loading screens, letterboxed cutscenes and 30 FPS cutscene caps. It waits for a stable warm-up
  with no shader-cache writes before measuring.
- Settings lock: backup, read-only benchmark profile, byte-exact restore. `VSYNC_CAPPED` flag.
- `Run-ViceBench.bat` one-click launcher.
