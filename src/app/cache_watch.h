// SPDX-License-Identifier: GPL-3.0-or-later
// Watches shader-cache folders (NVIDIA DXCache, AMD DxCache, D3DSCache, ...) and remembers when they were last
// written to: the driver writes there while the game is compiling shaders.
#pragma once
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <thread>
#include <vector>

namespace vb {

class CacheWatch {
public:
    ~CacheWatch() { stop(); }
    static std::vector<std::filesystem::path> default_dirs();
    // Returns the folders actually watched (missing ones are skipped).
    std::vector<std::filesystem::path> start(const std::vector<std::filesystem::path>& dirs);
    void stop();
    double last_write() const { return last_.load(); }  // QPC seconds, very negative when never

private:
    struct W { HANDLE dir; std::thread th; };
    std::vector<W*> w_;
    std::atomic<double> last_{-1e18};
    std::atomic<bool> stop_{false};
};

}  // namespace vb
