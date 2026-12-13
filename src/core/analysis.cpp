// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace vb {

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const double pos = std::clamp(p, 0.0, 100.0) / 100.0 * static_cast<double>(v.size() - 1);
    const size_t i = static_cast<size_t>(pos);
    const double frac = pos - static_cast<double>(i);
    return i + 1 < v.size() ? v[i] + (v[i + 1] - v[i]) * frac : v[i];
}

FrameStats compute_stats(std::vector<double> ft) {
    FrameStats s;
    s.frames = ft.size();
    if (ft.empty()) return s;
    const double n = static_cast<double>(ft.size());
    const double sum = std::accumulate(ft.begin(), ft.end(), 0.0);
    s.avg_ms = sum / n;
    s.avg_fps = sum > 0 ? 1000.0 * n / sum : 0;
    double var = 0;
    for (double x : ft) var += (x - s.avg_ms) * (x - s.avg_ms);
    s.stddev_ms = std::sqrt(var / n);
    s.p50_ms = percentile(ft, 50);
    s.p99_ms = percentile(ft, 99);
    std::sort(ft.begin(), ft.end(), std::greater<>());  // slowest first
    s.max_ms = ft.front();
    s.min_ms = ft.back();
    auto low = [&](double frac) {
        const size_t k = std::max<size_t>(1, static_cast<size_t>(n * frac));
        const double m = std::accumulate(ft.begin(), ft.begin() + static_cast<ptrdiff_t>(k), 0.0) / static_cast<double>(k);
        return m > 0 ? 1000.0 / m : 0;
    };
    s.low1_fps = low(0.01);
    s.low01_fps = low(0.001);
    return s;
}

LumaGrid downscale_bgra(const uint8_t* px, int w, int h, int stride) {
    LumaGrid g;
    if (!px || w < kGridW || h < kGridH) return g;
    g.v.assign(static_cast<size_t>(kGridW) * kGridH, 0.f);
    for (int gy = 0; gy < kGridH; ++gy) {
        const int y0 = gy * h / kGridH, y1 = (gy + 1) * h / kGridH;
        for (int gx = 0; gx < kGridW; ++gx) {
            const int x0 = gx * w / kGridW, x1 = (gx + 1) * w / kGridW;
            // Every other pixel in each direction is plenty for a 160x90 average.
            double acc = 0;
            int cnt = 0;
            for (int y = y0; y < y1; y += 2) {
                const uint8_t* row = px + static_cast<size_t>(y) * stride;
                for (int x = x0; x < x1; x += 2) {
                    const uint8_t* p = row + static_cast<size_t>(x) * 4;
                    acc += 0.114 * p[0] + 0.587 * p[1] + 0.299 * p[2];
                    ++cnt;
                }
            }
            g.v[static_cast<size_t>(gy) * kGridW + gx] = cnt ? static_cast<float>(acc / cnt) : 0.f;
        }
    }
    return g;
}

namespace {
constexpr float kBarMean = 16.f, kBarMax = 24.f;

bool dark_row(const LumaGrid& g, int y) {
    double sum = 0;
    float mx = 0;
    for (int x = 0; x < kGridW; ++x) {
        sum += g.at(x, y);
        mx = std::max(mx, g.at(x, y));
    }
    return sum / kGridW < kBarMean && mx < kBarMax;
}

struct Region { int x0, y0, x1, y1; };
double region_diff(const LumaGrid& a, const LumaGrid& b, Region r) {
    double d = 0;
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) d += std::fabs(a.at(x, y) - b.at(x, y));
    return d / ((r.x1 - r.x0) * (r.y1 - r.y0));
}
}  // namespace

ProbeFeatures analyze(const LumaGrid& cur, const LumaGrid* prev) {
    ProbeFeatures f;
    if (cur.empty()) return f;
    f.mean = std::accumulate(cur.v.begin(), cur.v.end(), 0.0) / static_cast<double>(cur.v.size());

    int top = 0, bottom = 0;
    while (top < kGridH && dark_row(cur, top)) ++top;
    while (bottom < kGridH - top && dark_row(cur, kGridH - 1 - bottom)) ++bottom;
    f.top_bar = static_cast<double>(top) / kGridH;
    f.bottom_bar = static_cast<double>(bottom) / kGridH;
    if (f.top_bar > 0.08 && f.bottom_bar > 0.08 && top + bottom < kGridH) {
        double mid = 0;
        for (int y = top; y < kGridH - bottom; ++y)
            for (int x = 0; x < kGridW; ++x) mid += cur.at(x, y);
        mid /= static_cast<double>((kGridH - top - bottom) * kGridW);
        f.letterbox = mid > kBarMean * 1.5;  // picture between the bars, not just a black screen
    }

    if (prev && prev->v.size() == cur.v.size()) {
        f.diff = region_diff(cur, *prev, {0, 0, kGridW, kGridH});
        // HUD: a corner where a good share of cells hold still and show edges while the centre moves
        // (minimap, health, weapon icons). Counting cells copes with a HUD that fills only part of the corner.
        constexpr int cw = kGridW * 15 / 100, ch = kGridH * 15 / 100;
        const Region corners[] = {{0, 0, cw, ch}, {kGridW - cw, 0, kGridW, ch},
                                  {0, kGridH - ch, cw, kGridH}, {kGridW - cw, kGridH - ch, kGridW, kGridH}};
        const double centre = region_diff(cur, *prev, {cw, ch, kGridW - cw, kGridH - ch});
        if (centre > 2.0)
            for (const Region& r : corners) {
                int hits = 0;
                for (int y = r.y0; y < r.y1; ++y)
                    for (int x = r.x0; x < r.x1; ++x) {
                        const int nx = x + 1 < kGridW ? x + 1 : x - 1, ny = y + 1 < kGridH ? y + 1 : y - 1;
                        const double edge = std::fabs(cur.at(nx, y) - cur.at(x, y)) + std::fabs(cur.at(x, ny) - cur.at(x, y));
                        if (std::fabs(cur.at(x, y) - prev->at(x, y)) < 1.0 && edge > 8.0) ++hits;
                    }
                if (hits * 10 >= cw * ch) f.hud = true;  // >= 10% of the corner
            }
    }
    return f;
}

const char* block_name(Block b) {
    switch (b) {
    case Block::None: return "none";
    case Block::NoFrames: return "no_frames";
    case Block::Loading: return "loading_screen";
    case Block::Letterbox: return "letterbox_cutscene";
    case Block::CutsceneCap: return "cutscene_fps_cap";
    }
    return "?";
}

void Gate::add_frame(double t, double ft_ms) {
    recent_.push_back({t, ft_ms});
    last_frame_t_ = std::max(last_frame_t_, t);
    const double keep = std::max(c_.warmup_s, c_.cap_window_s) + 1.0;
    while (!recent_.empty() && recent_.front().t < last_frame_t_ - keep) recent_.pop_front();
}

bool Gate::window_stable(double now) const {
    std::vector<double> w;
    for (const F& f : recent_)
        if (f.t >= now - c_.warmup_s && f.t <= now) w.push_back(f.ft);
    if (w.size() < 10) return false;
    return percentile(w, 99) - percentile(w, 50) < c_.jitter_ms && *std::max_element(w.begin(), w.end()) < c_.spike_ms;
}

double Gate::trailing_fps(double now, double window) const {
    double first = 0, last = 0;
    size_t n = 0;
    for (const F& f : recent_)
        if (f.t >= now - window && f.t <= now) {
            if (!n) first = f.t;
            last = f.t;
            ++n;
        }
    // Need a window mostly covered by frames, or a short burst would look like any rate.
    if (n < 3 || last - first < window * 0.75) return 0;
    return static_cast<double>(n - 1) / (last - first);
}

void Gate::close(double end) {
    end = std::max(end, cur_begin_);
    if (end > cur_begin_) iv_.push_back({cur_begin_, end});
    closed_ += end - cur_begin_;
    measuring_ = false;
}

void Gate::tick(double now, const ProbeFeatures* probe, double last_cache_write) {
    if (done_) return;
    now_ = now;
    const double prev_tick = prev_tick_ == kNever ? now : prev_tick_;
    prev_tick_ = now;

    if (probe) {
        last_probe_t_ = now;
        if (probe->hud) last_hud_t_ = now;
        if (probe->diff >= 0 && probe->diff < c_.static_diff) {
            if (static_since_ == kNever) static_since_ = prev_tick;
        } else {
            static_since_ = kNever;
        }
    }

    Block b = Block::None;
    double onset = prev_tick;  // last tick that still looked like gameplay
    const double fps = trailing_fps(now, c_.cap_window_s);
    if (now - last_frame_t_ > c_.no_frames_s) {
        b = Block::NoFrames;
        onset = last_frame_t_ == kNever ? now : last_frame_t_;
    } else if (probe && probe->letterbox) {
        b = Block::Letterbox;
    } else if (static_since_ != kNever && now - static_since_ >= c_.static_s) {
        b = Block::Loading;
        onset = static_since_;
    } else if (probe && fps >= c_.cap_lo && fps <= c_.cap_hi && now - last_hud_t_ > 1.0) {
        b = Block::CutsceneCap;
        onset = now - c_.cap_window_s;  // the cap was already on for the whole window
    }

    if (b != Block::None) {
        if (measuring_) close(onset);
        if (block_ == b) pauses_.back().end = now;
        else {
            double begin = block_ == Block::None ? std::min(onset, now) : now;
            if (!pauses_.empty()) begin = std::max(begin, pauses_.back().end);  // pauses never overlap
            pauses_.push_back({begin, now, b});
        }
        unblocked_since_ = kNever;
        block_ = b;
        return;
    }
    block_ = Block::None;
    if (unblocked_since_ == kNever) unblocked_since_ = now;

    if (!measuring_ && now - unblocked_since_ >= c_.warmup_s && now - last_cache_write >= c_.warmup_s &&
        window_stable(now)) {
        measuring_ = true;
        cur_begin_ = now;
    }
    if (measuring_ && closed_ + (now - cur_begin_) >= c_.duration_s) {
        close(cur_begin_ + (c_.duration_s - closed_));
        done_ = true;
    }
}

void Gate::finish() {
    if (measuring_) close(now_);
}

bool Gate::in_measured(double t) const {
    for (const Interval& i : iv_)
        if (t > i.begin && t <= i.end) return true;
    return measuring_ && t > cur_begin_ && t <= now_;
}

}  // namespace vb
