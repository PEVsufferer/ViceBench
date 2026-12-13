// SPDX-License-Identifier: GPL-3.0-or-later
// ViceBench: external frame-time benchmarker. Launches the game, times its presents through ETW (DXGI Present
// events; Windows.Graphics.Capture frame times when ETW is unavailable), watches the picture through WGC to skip
// loading screens, cutscenes and shader-compile hitches, measures DURATION seconds of gameplay, then closes the
// game and writes frametimes.csv, summary.json, report.txt and screenshot.png. Nothing is injected into the game.
#include "analysis.h"
#include "cache_watch.h"
#include "etw_session.h"
#include "game_process.h"
#include "report.h"
#include "settings_lock.h"
#include "version.h"
#include "wgc_capture.h"

#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>

namespace fs = std::filesystem;
using namespace vb;

namespace {
double qpc_s() {
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / freq;
}

struct Options {
    std::wstring game_exe, game_args, label = L"run", settings_file, settings_profile, out, process_name;
    std::vector<fs::path> cache_dirs;
    std::wstring frame_source = L"auto";
    double duration = 60, warmup = 5, screenshot_at = 30, timeout = 300;
};

void usage() {
    std::printf(
        "ViceBench %s - external frame-time benchmarker (GPL-3.0-or-later)\n\n"
        "ViceBench.exe --game-exe <exe> --out <dir> [options]\n"
        "  --game-args <text>          arguments for the game\n"
        "  --game-args-env <VAR>       read the game arguments from environment variable VAR (for .bat files)\n"
        "  --label <name>              build label written to the results (default: run)\n"
        "  --settings-file <file>      game settings file: backed up, locked read-only during the run, restored after\n"
        "  --settings-profile <file>   copied over the settings file for the run (default: keep its contents)\n"
        "  --duration <s>              gameplay seconds to measure (default 60)\n"
        "  --warmup <s>                stable seconds required before measuring, and after every pause (default 5)\n"
        "  --screenshot-at <s>         measured second at which screenshot.png is taken (default 30)\n"
        "  --timeout <s>               give up after this many seconds in total (default 300)\n"
        "  --shader-cache-dir <dir>    shader cache to watch, repeatable (default: the NVIDIA/AMD/Intel/D3D caches)\n"
        "  --process-name <exe>        also treat this process as the game when it starts after the launch\n"
        "  --frame-source auto|etw|wgc frame timing source (default auto: ETW, WGC if ETW is unavailable)\n"
        "Exit code: 0 complete, 1 run incomplete (see summary.json status), 2 bad arguments, 3 setup failed.\n",
        VICEBENCH_VERSION_STRING);
}

bool parse(int argc, wchar_t** argv, Options& o, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") return false;
        if (i + 1 >= argc) {
            err = "missing value for " + narrow(a);
            return false;
        }
        const std::wstring v = argv[++i];
        auto num = [&](double& d) {
            wchar_t* end = nullptr;
            d = wcstod(v.c_str(), &end);
            if (end == v.c_str() || *end || !(d >= 0)) err = "bad number for " + narrow(a) + ": " + narrow(v);
        };
        if (a == L"--game-exe") o.game_exe = v;
        else if (a == L"--game-args") o.game_args = v;
        else if (a == L"--game-args-env") {  // from a .bat: arguments with their own quotes survive intact
            wchar_t* e = nullptr;
            size_t n = 0;
            if (!_wdupenv_s(&e, &n, v.c_str()) && e) {
                o.game_args = e;
                free(e);
            }
        }
        else if (a == L"--label") o.label = v;
        else if (a == L"--settings-file") o.settings_file = v;
        else if (a == L"--settings-profile") o.settings_profile = v;
        else if (a == L"--out") o.out = v;
        else if (a == L"--process-name") o.process_name = v;
        else if (a == L"--shader-cache-dir") o.cache_dirs.push_back(v);
        else if (a == L"--frame-source") o.frame_source = v;
        else if (a == L"--duration") num(o.duration);
        else if (a == L"--warmup") num(o.warmup);
        else if (a == L"--screenshot-at") num(o.screenshot_at);
        else if (a == L"--timeout") num(o.timeout);
        else err = "unknown option " + narrow(a);
        if (!err.empty()) return false;
    }
    if (o.game_exe.empty() || o.out.empty()) err = "--game-exe and --out are required";
    else if (!fs::is_regular_file(o.game_exe)) err = "game exe not found: " + narrow(o.game_exe);
    else if (o.duration <= 0 || o.timeout <= 0) err = "--duration and --timeout must be above 0";
    else if (o.frame_source != L"auto" && o.frame_source != L"etw" && o.frame_source != L"wgc")
        err = "--frame-source must be auto, etw or wgc";
    else if (o.settings_profile.size() && o.settings_file.empty()) err = "--settings-profile needs --settings-file";
    return err.empty();
}

// Settings are restored exactly once, by whoever gets there first: normal exit or the console close handler.
std::mutex g_settings_mu;
SettingsLock* g_settings = nullptr;
bool restore_settings(std::string& err) {
    std::lock_guard lk(g_settings_mu);
    return !g_settings || g_settings->restore(err);
}
std::atomic<bool> g_abort{false};
HANDLE g_cleanup_done = nullptr;
BOOL WINAPI on_console(DWORD) {
    g_abort = true;
    // Give the main loop a moment to shut the game down, then make sure the settings come back regardless.
    if (WaitForSingleObject(g_cleanup_done, 4000) != WAIT_OBJECT_0) {
        std::string err;
        restore_settings(err);
    }
    return TRUE;
}

void say(double t, const char* fmt, ...) {
    std::printf("[%6.1fs] ", t);
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
    std::fflush(stdout);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options o;
    std::string err;
    if (argc >= 2 && (!wcscmp(argv[1], L"--version"))) {
        std::printf("ViceBench %s\n", VICEBENCH_VERSION_STRING);
        return 0;
    }
    if (!parse(argc, argv, o, err)) {
        if (!err.empty()) std::fprintf(stderr, "ViceBench: %s\n\n", err.c_str());
        usage();
        return 2;
    }
    if (o.screenshot_at > o.duration) o.screenshot_at = o.duration;
    // Off-screen and background windows get power-throttled (timers coalesced) after a while; a benchmark must not be.
    PROCESS_POWER_THROTTLING_STATE pt{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                      PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    g_cleanup_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(on_console, TRUE);

    const fs::path out = o.out;
    std::error_code ec;
    fs::create_directories(out, ec);
    for (const char* f : {"frametimes.csv", "summary.json", "report.txt", "screenshot.png"}) fs::remove(out / f, ec);

    RunInfo info;
    info.version = VICEBENCH_VERSION_STRING;
    info.label = narrow(o.label);
    info.game_exe = narrow(o.game_exe);
    info.duration_s = o.duration;
    info.warmup_s = o.warmup;
    info.settings_file = narrow(o.settings_file);
    info.settings_profile = narrow(o.settings_profile);
    const double t0 = qpc_s();
    info.t0_qpc_s = t0;
    auto rel = [&] { return qpc_s() - t0; };
    std::printf("ViceBench %s  label \"%s\"  output %s\n", info.version.c_str(), info.label.c_str(), narrow(out.wstring()).c_str());

    // Settings lock first, so the game reads the benchmark profile from its very first frame.
    SettingsLock lock;
    if (!o.settings_file.empty()) {
        std::string note;
        if (!SettingsLock::recover_stale(o.settings_file, note, err)) {
            std::fprintf(stderr, "ViceBench: %s\n", err.c_str());
            return 3;
        }
        if (!note.empty()) {
            info.notes.push_back(note);
            say(rel(), "%s", note.c_str());
        }
        {
            std::lock_guard lk(g_settings_mu);
            g_settings = &lock;
        }
        if (!lock.apply(o.settings_file, o.settings_profile, err)) {
            std::string e2;
            restore_settings(e2);
            std::fprintf(stderr, "ViceBench: %s\n", err.c_str());
            return 3;
        }
        info.settings_locked = true;
        say(rel(), "settings locked read-only: %s", info.settings_file.c_str());
    }

    CacheWatch cache;
    const auto watched = cache.start(o.cache_dirs.empty() ? CacheWatch::default_dirs() : o.cache_dirs);
    for (const auto& d : watched) say(rel(), "watching shader cache %s", narrow(d.wstring()).c_str());
    if (watched.empty()) info.notes.push_back("no shader cache folder found to watch");

    EtwPresentTrace etw;
    bool use_etw = false;
    if (o.frame_source != L"wgc") {
        use_etw = etw.start(err);
        if (!use_etw) {
            say(rel(), "ETW unavailable (%s)%s", err.c_str(), o.frame_source == L"etw" ? "" : "; using WGC frame times");
            if (o.frame_source == L"etw") {
                std::string e2;
                restore_settings(e2);
                return 3;
            }
            info.flags.push_back("ETW_UNAVAILABLE");
            info.notes.push_back("ETW: " + err);
        }
    }
    info.frame_source = use_etw ? "etw_dxgi_present" : "wgc_frame_arrival";

    Launched game;
    if (!launch_game(o.game_exe, o.game_args, game, err)) {
        std::fprintf(stderr, "ViceBench: %s\n", err.c_str());
        etw.stop();
        cache.stop();
        std::string e2;
        restore_settings(e2);
        return 3;
    }
    say(rel(), "started %s (pid %lu)", info.game_exe.c_str(), game.pid);

    GateConfig gc;
    gc.warmup_s = o.warmup;
    gc.duration_s = o.duration;
    Gate gate(gc);
    WgcCapture cap;
    GameWindow win;
    std::vector<FrameRec> frames;
    double last_t = -1;
    LumaGrid prev_grid;
    struct Pending { double t; bool has; ProbeFeatures f; };
    std::deque<Pending> pending;
    // The gate runs this far behind real time, so late-delivered present events (ETW flushes once a second) are in.
    const double lag = use_etw ? 1.5 : 0.3;
    CpuFrame shot;
    bool shot_taken = false;
    std::string status;
    double next_proc_check = 0, next_report = 5, capture_retry = 0;
    Block last_block = Block::None;
    bool was_measuring = false;

    for (;;) {
        const double now = qpc_s(), r = now - t0;
        if (g_abort) { status = "ABORTED"; break; }
        if (r > o.timeout) { status = win.hwnd ? "TIMEOUT" : "NO_WINDOW"; break; }
        if (r >= next_proc_check) {
            next_proc_check = r + 1;
            const auto pids = game_processes(game, o.process_name);
            if (pids.empty()) { status = "GAME_EXITED"; break; }
            if (win.hwnd && !IsWindow(win.hwnd)) {
                say(r, "game window closed; looking for it again");
                cap.stop();
                win = {};
                prev_grid = {};
            }
            if (!win.hwnd) {
                win = find_game_window(pids);
                if (win.hwnd) {
                    info.window_title = narrow(win.title);
                    info.process_name = [&] {
                        std::wstring n;
                        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, win.pid)) {
                            wchar_t b[MAX_PATH];
                            DWORD sz = MAX_PATH;
                            if (QueryFullProcessImageNameW(h, 0, b, &sz)) n = fs::path(b).filename().wstring();
                            CloseHandle(h);
                        }
                        return narrow(n);
                    }();
                    etw.set_pid(win.pid);
                    if (IsIconic(win.hwnd)) ShowWindow(win.hwnd, SW_SHOWNOACTIVATE);  // minimized windows draw nothing
                    say(r, "game window \"%s\" (%s, pid %lu)", info.window_title.c_str(), info.process_name.c_str(), win.pid);
                }
            }
            if (win.hwnd && !cap.running() && r >= capture_retry) {
                if (!cap.start(win.hwnd, err)) {
                    say(r, "%s; retrying", err.c_str());
                    capture_retry = r + 5;
                }
            }
        }

        // New frames, in time order, as frame-to-frame intervals.
        std::vector<double> ts = use_etw ? etw.take() : cap.take_frame_times();
        if (use_etw) cap.take_frame_times();  // keep the WGC queue from growing
        std::sort(ts.begin(), ts.end());
        for (double t : ts) {
            if (t <= last_t) continue;
            if (last_t > 0) {
                const double ft = (t - last_t) * 1000.0;
                frames.push_back({t, ft, false});
                gate.add_frame(t, ft);
            }
            last_t = t;
        }

        // Luma probe of the newest captured frame.
        Pending pd{now, false, {}};
        CpuFrame cf;
        if (cap.running() && cap.latest(cf)) {
            LumaGrid g = downscale_bgra(cf.bgra.data(), cf.w, cf.h, cf.w * 4);
            if (!g.empty()) {
                pd.f = analyze(g, prev_grid.empty() ? nullptr : &prev_grid);
                pd.has = true;
                prev_grid = std::move(g);
            }
        }
        pending.push_back(pd);
        while (!pending.empty() && pending.front().t <= now - lag) {
            const Pending& p = pending.front();
            gate.tick(p.t, p.has ? &p.f : nullptr, cache.last_write());
            pending.pop_front();
        }

        if (gate.block() != last_block) {
            say(r, gate.block() == Block::None ? "gameplay (block cleared)" : "paused: %s", block_name(gate.block()));
            last_block = gate.block();
        }
        if (gate.measuring() != was_measuring) {
            say(r, gate.measuring() ? "measuring (%.1f s done)" : "measurement paused at %.1f s", gate.measured_s());
            was_measuring = gate.measuring();
        }
        if (!shot_taken && gate.measuring() && gate.measured_s() >= o.screenshot_at && cf.w > 0) {
            if (save_png(out / "screenshot.png", cf, err)) {
                shot_taken = true;
                info.screenshot = "screenshot.png";
                info.screenshot_measured_s = gate.measured_s();
                say(r, "screenshot.png saved (%dx%d)", cf.w, cf.h);
            } else {
                say(r, "screenshot failed: %s", err.c_str());
                shot_taken = true;
            }
        }
        if (cf.w > 0) shot = std::move(cf);
        if (r >= next_report) {
            next_report = r + 5;
            say(r, "%s, %.1f / %.0f s measured, %zu frames", gate.measuring() ? "measuring" : "waiting", gate.measured_s(),
                o.duration, frames.size());
        }
        if (gate.done()) { status = "OK"; break; }
        Sleep(250);
    }
    gate.finish();
    say(rel(), "run ended: %s", status.c_str());

    if (!shot_taken && shot.w > 0 && save_png(out / "screenshot.png", shot, err)) {  // short run: last frame instead
        info.screenshot = "screenshot.png";
        info.screenshot_measured_s = gate.measured_s();
        info.notes.push_back("screenshot taken at the end of the run (measurement did not reach --screenshot-at)");
    }

    // Shut down: settings first when aborting (the console may be killed in ~5 s), the game first otherwise.
    std::string serr;
    bool restored = true;
    if (status == "ABORTED") restored = restore_settings(serr);
    cap.stop();
    for (const auto& l : close_game(game, o.process_name, status == "ABORTED" ? 2000 : 10000)) say(rel(), "%s", l.c_str());
    etw.stop();
    cache.stop();
    if (status != "ABORTED") restored = restore_settings(serr);
    {
        std::lock_guard lk(g_settings_mu);
        g_settings = nullptr;
    }
    if (!o.settings_file.empty()) {
        info.settings_restored = restored;
        if (restored) say(rel(), "settings restored");
        else {
            say(rel(), "SETTINGS NOT RESTORED: %s", serr.c_str());
            info.notes.push_back("settings restore failed: " + serr);
            info.flags.push_back("SETTINGS_NOT_RESTORED");
        }
    }
    CloseHandle(game.process);

    std::vector<double> measured;
    for (FrameRec& f : frames)
        if ((f.measured = gate.in_measured(f.t))) measured.push_back(f.ft_ms);
    info.status = status;
    info.stats = compute_stats(measured);
    for (const auto& f : stat_flags(info.stats, gate.measured_s(), o.duration)) info.flags.push_back(f);
    info.measured_s = gate.measured_s();
    info.measure_start_s = gate.measure_start() < 0 ? -1 : gate.measure_start() - t0;
    info.total_s = rel();
    for (const Interval& i : gate.intervals()) info.intervals.push_back({i.begin - t0, i.end - t0});
    for (const Pause& p : gate.pauses()) info.pauses.push_back({p.begin - t0, p.end - t0, p.reason});

    const bool ok = write_frametimes_csv(out / "frametimes.csv", frames, t0) &
                    write_text(out / "summary.json", summary_json(info)) & write_text(out / "report.txt", report_text(info));
    std::printf("\n%s", report_text(info).c_str());
    SetEvent(g_cleanup_done);
    if (!ok) {
        std::fprintf(stderr, "ViceBench: could not write results to %s\n", narrow(out.wstring()).c_str());
        return 3;
    }
    return status == "OK" && restored ? 0 : 1;
}
