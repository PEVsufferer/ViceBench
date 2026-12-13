// SPDX-License-Identifier: GPL-3.0-or-later
// frametimes.csv, summary.json and report.txt.
#pragma once
#include "analysis.h"

#include <filesystem>
#include <string>
#include <vector>

namespace vb {

struct FrameRec { double t; double ft_ms; bool measured; };

struct RunInfo {
    std::string version, label, status = "OK", frame_source, game_exe, process_name, window_title;
    std::vector<std::string> flags, notes;
    FrameStats stats;
    double duration_s = 0, warmup_s = 0, measured_s = 0, measure_start_s = -1, total_s = 0, t0_qpc_s = 0;
    std::vector<Pause> pauses;        // times relative to t0
    std::vector<Interval> intervals;  // times relative to t0
    std::string settings_file, settings_profile;
    bool settings_locked = false, settings_restored = false;
    std::string screenshot;  // file name, empty when none was taken
    double screenshot_measured_s = -1;
};

constexpr double kVsyncStddevMs = 0.05;
std::vector<std::string> stat_flags(const FrameStats& s, double measured_s, double duration_s);
std::string json_escape(const std::string& s);
std::string summary_json(const RunInfo& r);
std::string report_text(const RunInfo& r);
bool write_frametimes_csv(const std::filesystem::path& p, const std::vector<FrameRec>& frames, double t0);
bool write_text(const std::filesystem::path& p, const std::string& s);

}  // namespace vb
