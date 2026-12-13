// SPDX-License-Identifier: GPL-3.0-or-later
// Real-time ETW session on Microsoft-Windows-DXGI Present events (D3D12 and D3D11 swap chains both present through
// DXGI), filtered to one process. Needs administrator rights (or the Performance Log Users group).
#pragma once
#include <windows.h>
#include <evntcons.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vb {

class EtwPresentTrace {
public:
    ~EtwPresentTrace() { stop(); }
    bool start(std::string& err);
    void stop();
    void set_pid(DWORD pid) { pid_ = pid; }
    std::vector<double> take();  // Present_Start times (QPC seconds) for the pid since the last call
    uint64_t events_seen() const { return seen_; }

private:
    static void WINAPI on_event(PEVENT_RECORD e);
    std::wstring name_;
    uint64_t session_ = 0, trace_ = 0;
    std::thread thread_;
    std::atomic<DWORD> pid_{0};
    std::atomic<uint64_t> seen_{0};
    std::mutex mu_;
    std::vector<double> times_;
    double qpc_freq_ = 1;
};

}  // namespace vb
