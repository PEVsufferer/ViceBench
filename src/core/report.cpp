// SPDX-License-Identifier: GPL-3.0-or-later
#include "report.h"

#include <cstdio>
#include <fstream>

namespace vb {
namespace {
std::string num(double v, int prec = 3) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", prec, v);
    return b;
}
std::string q(const std::string& s) { return "\"" + json_escape(s) + "\""; }
}  // namespace

std::vector<std::string> stat_flags(const FrameStats& s, double measured_s, double duration_s) {
    std::vector<std::string> f;
    if (s.frames >= 2 && s.stddev_ms < kVsyncStddevMs) f.push_back("VSYNC_CAPPED");
    if (measured_s + 0.05 < duration_s) f.push_back("SHORT_RUN");
    if (s.frames == 0) f.push_back("NO_FRAMES");
    return f;
}

std::string json_escape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else {
                o += static_cast<char>(c);
            }
        }
    }
    return o;
}

std::string summary_json(const RunInfo& r) {
    std::string j = "{\n";
    j += "  \"tool\": \"ViceBench\",\n  \"version\": " + q(r.version) + ",\n";
    j += "  \"label\": " + q(r.label) + ",\n  \"status\": " + q(r.status) + ",\n";
    j += "  \"frame_source\": " + q(r.frame_source) + ",\n";
    j += "  \"game_exe\": " + q(r.game_exe) + ",\n  \"process_name\": " + q(r.process_name) + ",\n";
    j += "  \"window_title\": " + q(r.window_title) + ",\n";
    j += "  \"flags\": [";
    for (size_t i = 0; i < r.flags.size(); ++i) j += (i ? ", " : "") + q(r.flags[i]);
    j += "],\n";
    const FrameStats& s = r.stats;
    j += "  \"frames\": " + std::to_string(s.frames) + ",\n";
    j += "  \"avg_fps\": " + num(s.avg_fps) + ",\n  \"low_1pct_fps\": " + num(s.low1_fps) + ",\n";
    j += "  \"low_0_1pct_fps\": " + num(s.low01_fps) + ",\n";
    j += "  \"frametime_ms\": {\"avg\": " + num(s.avg_ms, 4) + ", \"p50\": " + num(s.p50_ms, 4) + ", \"p99\": " +
         num(s.p99_ms, 4) + ", \"min\": " + num(s.min_ms, 4) + ", \"max\": " + num(s.max_ms, 4) +
         ", \"stddev\": " + num(s.stddev_ms, 4) + "},\n";
    j += "  \"duration_s\": " + num(r.duration_s) + ",\n  \"warmup_s\": " + num(r.warmup_s) + ",\n";
    j += "  \"measured_s\": " + num(r.measured_s) + ",\n  \"measure_start_s\": " + num(r.measure_start_s) + ",\n";
    j += "  \"total_s\": " + num(r.total_s) + ",\n  \"t0_qpc_s\": " + num(r.t0_qpc_s, 6) + ",\n";
    j += "  \"measured_intervals\": [";
    for (size_t i = 0; i < r.intervals.size(); ++i)
        j += std::string(i ? ", " : "") + "[" + num(r.intervals[i].begin) + ", " + num(r.intervals[i].end) + "]";
    j += "],\n  \"pauses\": [";
    for (size_t i = 0; i < r.pauses.size(); ++i)
        j += std::string(i ? "," : "") + "\n    {\"reason\": " + q(block_name(r.pauses[i].reason)) +
             ", \"begin_s\": " + num(r.pauses[i].begin) + ", \"end_s\": " + num(r.pauses[i].end) + "}";
    j += r.pauses.empty() ? "],\n" : "\n  ],\n";
    j += "  \"settings\": {\"file\": " + q(r.settings_file) + ", \"profile\": " + q(r.settings_profile) +
         ", \"locked\": " + (r.settings_locked ? "true" : "false") +
         ", \"restored\": " + (r.settings_restored ? "true" : "false") + "},\n";
    j += "  \"screenshot\": " + (r.screenshot.empty() ? std::string("null") : q(r.screenshot)) + ",\n";
    j += "  \"screenshot_measured_s\": " + num(r.screenshot_measured_s) + ",\n";
    j += "  \"notes\": [";
    for (size_t i = 0; i < r.notes.size(); ++i) j += (i ? ", " : "") + q(r.notes[i]);
    j += "]\n}\n";
    return j;
}

std::string report_text(const RunInfo& r) {
    const FrameStats& s = r.stats;
    std::string t = "ViceBench " + r.version + " report\n";
    t += "Label:         " + r.label + "\n";
    t += "Status:        " + r.status + "\n";
    t += "Game:          " + r.game_exe + "\n";
    t += "Process:       " + r.process_name + (r.window_title.empty() ? "" : "  (\"" + r.window_title + "\")") + "\n";
    t += "Frame source:  " + r.frame_source + "\n";
    std::string fl;
    for (const auto& f : r.flags) fl += (fl.empty() ? "" : ", ") + f;
    t += "Flags:         " + (fl.empty() ? std::string("none") : fl) + "\n\n";
    t += "Measured:      " + num(r.measured_s, 1) + " s of " + num(r.duration_s, 1) + " s (warmup " +
         num(r.warmup_s, 1) + " s, started at " + num(r.measure_start_s, 1) + " s, run " + num(r.total_s, 1) + " s)\n";
    t += "Frames:        " + std::to_string(s.frames) + "\n";
    t += "Avg FPS:       " + num(s.avg_fps, 1) + "\n";
    t += "1% low:        " + num(s.low1_fps, 1) + " FPS\n";
    t += "0.1% low:      " + num(s.low01_fps, 1) + " FPS\n";
    t += "Frame time:    avg " + num(s.avg_ms, 2) + " ms, p50 " + num(s.p50_ms, 2) + ", p99 " + num(s.p99_ms, 2) +
         ", max " + num(s.max_ms, 2) + ", stddev " + num(s.stddev_ms, 3) + "\n\n";
    t += "Pauses:        " + std::to_string(r.pauses.size()) + "\n";
    for (const Pause& p : r.pauses)
        t += "  " + num(p.begin, 1) + " - " + num(p.end, 1) + " s  " + block_name(p.reason) + "\n";
    t += "\nSettings:      " + (r.settings_file.empty() ? std::string("not managed") : r.settings_file) + "\n";
    if (!r.settings_file.empty())
        t += "  profile " + (r.settings_profile.empty() ? std::string("(current contents)") : r.settings_profile) +
             ", locked " + (r.settings_locked ? "yes" : "no") + ", restored " + (r.settings_restored ? "yes" : "no") +
             "\n";
    t += "Screenshot:    " + (r.screenshot.empty() ? std::string("none") : r.screenshot + " at " +
                                                                    num(r.screenshot_measured_s, 1) + " s measured") +
         "\n";
    for (const auto& n : r.notes) t += "Note: " + n + "\n";
    return t;
}

bool write_frametimes_csv(const std::filesystem::path& p, const std::vector<FrameRec>& frames, double t0) {
    std::ofstream f(p, std::ios::binary);
    f << "frame,time_s,frametime_ms,measured\n";
    size_t i = 0;
    for (const FrameRec& r : frames) f << i++ << ',' << num(r.t - t0, 6) << ',' << num(r.ft_ms, 4) << ',' << (r.measured ? 1 : 0) << '\n';
    return static_cast<bool>(f);
}

bool write_text(const std::filesystem::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary);
    f << s;
    return static_cast<bool>(f);
}

}  // namespace vb
