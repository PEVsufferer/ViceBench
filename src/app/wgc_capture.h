// SPDX-License-Identifier: GPL-3.0-or-later
// Windows.Graphics.Capture of one window: frame arrival times (the fallback frame source), the latest frame for the
// luma probe, and PNG screenshots via WIC.
#pragma once
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace vb {

struct CpuFrame {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    double t = 0;  // QPC seconds
};

class WgcCapture {
public:
    WgcCapture();
    ~WgcCapture();
    bool start(HWND hwnd, std::string& err);
    void stop();
    bool running() const;
    bool closed() const;                   // the window went away
    std::vector<double> take_frame_times();  // QPC seconds of frames that arrived since the last call
    bool latest(CpuFrame& out);            // copies the newest frame to memory

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

bool save_png(const std::filesystem::path& file, const CpuFrame& f, std::string& err);

}  // namespace vb
