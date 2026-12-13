// SPDX-License-Identifier: GPL-3.0-or-later
// Pure analysis: frame-time statistics, the downscaled luma probe and the benchmark gate.
#pragma once
#include <cstdint>
#include <deque>
#include <vector>

namespace vb {

struct FrameStats {
    size_t frames = 0;
    double avg_fps = 0, avg_ms = 0, p50_ms = 0, p99_ms = 0, stddev_ms = 0, min_ms = 0, max_ms = 0;
    double low1_fps = 0;   // 1000 / mean of the slowest 1% frame times
    double low01_fps = 0;  // same for the slowest 0.1%
};
double percentile(std::vector<double> v, double p);  // p in [0,100], linear interpolation
FrameStats compute_stats(std::vector<double> frametimes_ms);

// Luma grid: the frame box-averaged down to kGridW x kGridH, values 0..255.
constexpr int kGridW = 160, kGridH = 90;
struct LumaGrid {
    std::vector<float> v;
    bool empty() const { return v.empty(); }
    float at(int x, int y) const { return v[static_cast<size_t>(y) * kGridW + x]; }
};
LumaGrid downscale_bgra(const uint8_t* px, int w, int h, int stride);

struct ProbeFeatures {
    double mean = 0;
    double diff = -1;  // mean |cur - prev| over the grid, -1 without a previous grid
    double top_bar = 0, bottom_bar = 0;  // fraction of the height that is black bar
    bool letterbox = false;  // both bars > 8% with picture between them
    bool hud = false;        // a corner holds a static, detailed overlay while the scene moves
};
ProbeFeatures analyze(const LumaGrid& cur, const LumaGrid* prev);

enum class Block { None, NoFrames, Loading, Letterbox, CutsceneCap };
const char* block_name(Block b);

struct GateConfig {
    double warmup_s = 5, duration_s = 60;
    double jitter_ms = 10;   // warmup window: p99 - p50 frame time below this
    double spike_ms = 50;    // warmup window: no frame time at or above this
    double static_s = 1.5;   // probe unchanged this long = static loading screen
    double static_diff = 0.35;
    double no_frames_s = 1.0;
    double cap_lo = 29.5, cap_hi = 30.5, cap_window_s = 2.0;
};
struct Interval { double begin, end; };
struct Pause { double begin, end; Block reason; };

// Decides when frames count. Measuring starts after warmup_s of unblocked, stable frames with no shader-cache
// writes, pauses (and needs a fresh warmup) whenever a block is seen, and stops after duration_s measured.
class Gate {
public:
    explicit Gate(const GateConfig& c) : c_(c) {}
    void add_frame(double t, double ft_ms);
    void tick(double now, const ProbeFeatures* probe, double last_cache_write);
    void finish();  // closes an open interval at the last tick (incomplete runs)

    bool measuring() const { return measuring_; }
    bool done() const { return done_; }
    double measured_s() const { return closed_ + (measuring_ ? now_ - cur_begin_ : 0.0); }
    double measure_start() const { return !iv_.empty() ? iv_.front().begin : (measuring_ ? cur_begin_ : -1.0); }
    Block block() const { return block_; }
    const std::vector<Interval>& intervals() const { return iv_; }
    const std::vector<Pause>& pauses() const { return pauses_; }
    bool in_measured(double t) const;

private:
    static constexpr double kNever = -1e18;
    struct F { double t, ft; };
    bool window_stable(double now) const;
    double trailing_fps(double now, double window) const;
    void close(double end);

    GateConfig c_;
    std::deque<F> recent_;
    double last_frame_t_ = kNever, prev_tick_ = kNever, last_probe_t_ = kNever, static_since_ = kNever;
    double last_hud_t_ = kNever;
    double unblocked_since_ = kNever, cur_begin_ = 0, closed_ = 0, now_ = 0;
    bool measuring_ = false, done_ = false;
    Block block_ = Block::None;
    std::vector<Interval> iv_;
    std::vector<Pause> pauses_;
};

}  // namespace vb
