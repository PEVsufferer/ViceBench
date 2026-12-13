// SPDX-License-Identifier: GPL-3.0-or-later
// Assert-style unit tests for vicebench_core. Exit code 0 = all passed.
#include "analysis.h"
#include "report.h"
#include "settings_lock.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>

using namespace vb;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            ++g_fail;                                                         \
        }                                                                     \
    } while (0)
static bool approx(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

static void test_stats() {
    CHECK(approx(percentile({1, 2, 3, 4, 5}, 50), 3));
    CHECK(approx(percentile({1, 2}, 50), 1.5));
    std::vector<double> ft(999, 10.0);
    ft.push_back(100.0);
    FrameStats s = compute_stats(ft);
    CHECK(s.frames == 1000);
    CHECK(approx(s.avg_ms, (999 * 10.0 + 100) / 1000));
    CHECK(approx(s.avg_fps, 1000.0 * 1000 / (999 * 10.0 + 100)));
    CHECK(approx(s.low01_fps, 10.0));                          // slowest 1 frame: 100 ms
    CHECK(approx(s.low1_fps, 1000.0 / ((100 + 9 * 10.0) / 10)));  // slowest 10 frames
    CHECK(approx(s.max_ms, 100) && approx(s.min_ms, 10));
    CHECK(stat_flags(s, 60, 60).empty());

    FrameStats v = compute_stats(std::vector<double>(500, 1000.0 / 60));
    CHECK(v.stddev_ms < kVsyncStddevMs);
    auto f = stat_flags(v, 60, 60);
    CHECK(f.size() == 1 && f[0] == "VSYNC_CAPPED");
    CHECK(stat_flags(v, 30, 60).back() == "SHORT_RUN");
    CHECK(compute_stats({}).frames == 0);
}

// BGRA image painter for probe tests.
struct Img {
    int w = 640, h = 360;
    std::vector<uint8_t> px = std::vector<uint8_t>(static_cast<size_t>(640) * 360 * 4, 0);
    void fill(int x0, int y0, int x1, int y1, uint8_t l) {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = p[1] = p[2] = l;
                p[3] = 255;
            }
    }
    LumaGrid grid() const { return downscale_bgra(px.data(), w, h, w * 4); }
};
static Img scene(int phase, bool bars, bool hud) {
    Img im;
    im.fill(0, 0, im.w, im.h, 90);
    for (int x = 0; x < im.w; x += 40) im.fill((x + phase * 13) % im.w, 0, std::min(im.w, (x + phase * 13) % im.w + 20), im.h, 200);
    if (bars) {
        im.fill(0, 0, im.w, im.h * 12 / 100, 0);
        im.fill(0, im.h - im.h * 12 / 100, im.w, im.h, 0);
    }
    if (hud)  // static detailed block in the top-left corner
        for (int i = 0; i < 6; ++i) im.fill(8 + i * 12, 8, 14 + i * 12, 40, i % 2 ? 255 : 10);
    return im;
}

static void test_probe() {
    LumaGrid a = scene(0, true, false).grid(), b = scene(1, true, false).grid();
    CHECK(a.v.size() == static_cast<size_t>(kGridW) * kGridH);
    ProbeFeatures f = analyze(b, &a);
    CHECK(f.letterbox);
    CHECK(f.top_bar > 0.08 && f.bottom_bar > 0.08);
    CHECK(f.diff > 1);

    ProbeFeatures g = analyze(scene(1, false, false).grid(), nullptr);
    CHECK(!g.letterbox && g.diff < 0);

    Img black;
    CHECK(!analyze(black.grid(), nullptr).letterbox);  // a black screen is not a cutscene

    LumaGrid h0 = scene(0, false, true).grid(), h1 = scene(1, false, true).grid();
    CHECK(analyze(h1, &h0).hud);
    CHECK(!analyze(scene(1, false, false).grid(), &a).hud);
    CHECK(analyze(h1, &h1).diff == 0);  // identical frames: static
}

// Simulated run: phases of frames at a given rate plus 4 Hz probe ticks.
struct Phase { const char* name; double len, fps; bool bars, hud, moving, spikes; };
static void test_gate() {
    const Phase phases[] = {
        {"loading", 4, 60, false, false, false, false},  {"cutscene_lb", 4, 30, true, false, true, false},
        {"cutscene_cap", 3, 30, false, false, true, false}, {"shader", 6, 60, false, true, true, true},
        {"gameplay1", 25, 60, false, true, true, false}, {"cutscene2", 4, 30, true, false, true, false},
        {"gameplay2", 120, 60, false, true, true, false}};
    GateConfig cfg;
    Gate gate(cfg);
    double t = 0, next_tick = 0.25, last_cache = -1e9, next_spike = 0;
    std::vector<std::pair<double, double>> span;  // phase begin/end
    ProbeFeatures probe;
    int moving = 0;
    for (const Phase& p : phases) {
        const double begin = t;
        span.push_back({begin, begin + p.len});
        while (t < begin + p.len && !gate.done()) {
            double ft = 1000.0 / p.fps;
            if (p.spikes && t >= next_spike) {
                ft = 120;
                last_cache = t;
                next_spike = t + 0.7;
            }
            t += ft / 1000;
            gate.add_frame(t, ft);
            while (next_tick <= t && !gate.done()) {
                probe.letterbox = p.bars;
                probe.hud = p.hud;
                probe.diff = p.moving ? 20 + (moving++ % 3) : 0;
                gate.tick(next_tick, &probe, last_cache);
                next_tick += 0.25;
            }
        }
    }
    CHECK(gate.done());
    CHECK(approx(gate.measured_s(), 60, 1e-6));
    const double g1 = span[4].first, g2 = span[6].first;
    std::printf("measure_start %.3f (gameplay1 at %.3f)\n", gate.measure_start(), g1);
    // Starts once the last shader spike is warmup_s old, which is inside gameplay1 and at most warmup_s + a tick in.
    CHECK(gate.measure_start() >= g1 && gate.measure_start() < g1 + cfg.warmup_s + 0.6);
    // Measured time lies only inside the gameplay phases.
    for (const Interval& iv : gate.intervals()) {
        const bool in1 = iv.begin >= span[4].first && iv.end <= span[4].second + 0.3;
        const bool in2 = iv.begin >= g2 + cfg.warmup_s && iv.end <= span[6].second;
        CHECK(in1 || in2);
    }
    CHECK(gate.intervals().size() == 2);
    bool saw[5] = {};
    for (const Pause& p : gate.pauses()) saw[static_cast<int>(p.reason)] = true;
    CHECK(saw[static_cast<int>(Block::Loading)]);
    CHECK(saw[static_cast<int>(Block::Letterbox)]);
    CHECK(saw[static_cast<int>(Block::CutsceneCap)]);
    CHECK(!gate.in_measured(span[5].first + 1));  // inside the interrupting cutscene
    CHECK(gate.in_measured(g1 + 10));

    // Frames stopping counts as a block and closes the interval at the last frame.
    Gate g(cfg);
    double tt = 0;
    for (int i = 0; i < 60 * 12; ++i) {
        tt += 1.0 / 60;
        g.add_frame(tt, 1000.0 / 60);
        if (i % 15 == 0) g.tick(tt, nullptr, -1e9);
    }
    CHECK(g.measuring());
    g.tick(tt + 1.5, nullptr, -1e9);
    CHECK(!g.measuring() && g.block() == Block::NoFrames);
    CHECK(approx(g.intervals().back().end, tt));
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
static bool readonly(const fs::path& p) { return (GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_READONLY) != 0; }

static void test_settings_lock() {
    const fs::path dir = fs::temp_directory_path() / ("vicebench_ut_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    const fs::path s = dir / "settings.ini", prof = dir / "profile.ini";
    std::ofstream(s, std::ios::binary) << "[picture]\nquality=original\n";
    std::ofstream(prof, std::ios::binary) << "[picture]\nquality=bench\n";
    std::string err, log;

    {  // profile applied read-only, then restored byte for byte
        SettingsLock l;
        CHECK(l.apply(s, prof, err));
        CHECK(slurp(s) == slurp(prof) && readonly(s));
        CHECK(l.restore(err));
        CHECK(slurp(s) == "[picture]\nquality=original\n" && !readonly(s));
        CHECK(!fs::exists(SettingsLock::backup_path(s)));
        CHECK(l.restore(err));  // idempotent
    }
    {  // no profile: current contents locked
        SettingsLock l;
        CHECK(l.apply(s, {}, err));
        CHECK(readonly(s) && slurp(s) == "[picture]\nquality=original\n");
        CHECK(l.restore(err) && !readonly(s));
    }
    {  // crash mid-run: the next run restores from the backup left behind
        SettingsLock l;
        CHECK(l.apply(s, prof, err));
        CHECK(SettingsLock::recover_stale(s, log, err));
        CHECK(!log.empty() && slurp(s) == "[picture]\nquality=original\n" && !readonly(s));
        CHECK(SettingsLock::recover_stale(s, log, err));
    }
    {  // file absent before the run: removed again afterwards
        const fs::path n = dir / "new.ini";
        SettingsLock l;
        CHECK(l.apply(n, prof, err));
        CHECK(fs::exists(n) && readonly(n));
        CHECK(l.restore(err));
        CHECK(!fs::exists(n) && !fs::exists(SettingsLock::absent_path(n)));
        SettingsLock m;
        CHECK(!m.apply(n, {}, err));  // nothing to lock
        CHECK(!m.apply(s, dir / "missing.ini", err));
    }
    {  // originally read-only file stays read-only
        SetFileAttributesW(s.c_str(), FILE_ATTRIBUTE_READONLY);
        SettingsLock l;
        CHECK(l.apply(s, prof, err) && l.restore(err));
        CHECK(readonly(s) && slurp(s) == "[picture]\nquality=original\n");
        SetFileAttributesW(s.c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

static void test_report() {
    CHECK(json_escape("a\"b\\c\n\x01") == "a\\\"b\\\\c\\n\\u0001");
    RunInfo r;
    r.label = "x\"y";
    r.pauses.push_back({1, 2, Block::Letterbox});
    const std::string j = summary_json(r);
    CHECK(j.find("\"label\": \"x\\\"y\"") != std::string::npos);
    CHECK(j.find("letterbox_cutscene") != std::string::npos);
    CHECK(report_text(r).find("letterbox_cutscene") != std::string::npos);
}

int main() {
    test_stats();
    test_probe();
    test_gate();
    test_settings_lock();
    test_report();
    std::printf(g_fail ? "%d check(s) FAILED\n" : "all unit tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
