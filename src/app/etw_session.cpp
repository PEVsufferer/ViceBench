// SPDX-License-Identifier: GPL-3.0-or-later
#include "etw_session.h"

#include <evntcons.h>
#include <evntrace.h>
#include <objbase.h>

#include <vector>

namespace vb {
namespace {
// Microsoft-Windows-DXGI {CA11C036-0102-4A2D-A6AD-F03CFED5D3C9}
constexpr GUID kDxgi = {0xCA11C036, 0x0102, 0x4A2D, {0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9}};
constexpr USHORT kPresentStart = 42, kPresentMpoStart = 55;
constexpr ULONGLONG kKeywordPresent = 0x2;

std::vector<BYTE> make_props(const std::wstring& name) {
    std::vector<BYTE> buf(sizeof(EVENT_TRACE_PROPERTIES) + (name.size() + 1) * sizeof(wchar_t) + 1024, 0);
    auto* p = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    p->Wnode.BufferSize = static_cast<ULONG>(buf.size());
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1;  // QPC timestamps, same clock as everything else here
    CoCreateGuid(&p->Wnode.Guid);
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    p->FlushTimer = 1;  // deliver at least once a second
    p->BufferSize = 64;
    p->MinimumBuffers = 8;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    return buf;
}
}  // namespace

void WINAPI EtwPresentTrace::on_event(PEVENT_RECORD e) {
    auto* self = static_cast<EtwPresentTrace*>(e->UserContext);
    if (!IsEqualGUID(e->EventHeader.ProviderId, kDxgi)) return;
    const USHORT id = e->EventHeader.EventDescriptor.Id;
    if (id != kPresentStart && id != kPresentMpoStart) return;
    ++self->seen_;
    const DWORD pid = self->pid_;
    if (!pid || e->EventHeader.ProcessId != pid) return;
    const double t = static_cast<double>(e->EventHeader.TimeStamp.QuadPart) / self->qpc_freq_;  // raw QPC
    std::lock_guard lk(self->mu_);
    self->times_.push_back(t);
}

bool EtwPresentTrace::start(std::string& err) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    qpc_freq_ = static_cast<double>(f.QuadPart);
    name_ = L"ViceBench-" + std::to_wstring(GetCurrentProcessId());

    auto props = make_props(name_);
    ControlTraceW(0, name_.c_str(), reinterpret_cast<EVENT_TRACE_PROPERTIES*>(props.data()), EVENT_TRACE_CONTROL_STOP);
    props = make_props(name_);
    TRACEHANDLE h = 0;
    ULONG rc = StartTraceW(&h, name_.c_str(), reinterpret_cast<EVENT_TRACE_PROPERTIES*>(props.data()));
    if (rc != ERROR_SUCCESS) {
        err = rc == ERROR_ACCESS_DENIED ? "ETW needs administrator rights (StartTrace: access denied)"
                                        : "StartTrace failed (" + std::to_string(rc) + ")";
        return false;
    }
    session_ = h;

    // Ask for the two Present_Start events only; older systems without event-id filters get the whole keyword.
    std::vector<BYTE> fbuf(sizeof(EVENT_FILTER_EVENT_ID) + sizeof(USHORT));
    auto* ids = reinterpret_cast<EVENT_FILTER_EVENT_ID*>(fbuf.data());
    ids->FilterIn = TRUE;
    ids->Count = 2;
    ids->Events[0] = kPresentStart;
    ids->Events[1] = kPresentMpoStart;
    EVENT_FILTER_DESCRIPTOR fd{reinterpret_cast<ULONGLONG>(ids), static_cast<ULONG>(fbuf.size()), EVENT_FILTER_TYPE_EVENT_ID};
    ENABLE_TRACE_PARAMETERS ep{};
    ep.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    ep.EnableFilterDesc = &fd;
    ep.FilterDescCount = 1;
    rc = EnableTraceEx2(h, &kDxgi, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, kKeywordPresent, 0, 0, &ep);
    if (rc != ERROR_SUCCESS)
        rc = EnableTraceEx2(h, &kDxgi, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, kKeywordPresent, 0, 0, nullptr);
    if (rc != ERROR_SUCCESS) {
        err = "EnableTraceEx2(DXGI) failed (" + std::to_string(rc) + ")";
        stop();
        return false;
    }

    EVENT_TRACE_LOGFILEW lf{};
    lf.LoggerName = name_.data();
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = &EtwPresentTrace::on_event;
    lf.Context = this;
    trace_ = OpenTraceW(&lf);
    if (trace_ == INVALID_PROCESSTRACE_HANDLE) {
        trace_ = 0;
        err = "OpenTrace failed (" + std::to_string(GetLastError()) + ")";
        stop();
        return false;
    }
    thread_ = std::thread([this] {
        TRACEHANDLE t = trace_;
        ProcessTrace(&t, 1, nullptr, nullptr);
    });
    return true;
}

void EtwPresentTrace::stop() {
    if (session_) {
        auto props = make_props(name_);
        ControlTraceW(session_, nullptr, reinterpret_cast<EVENT_TRACE_PROPERTIES*>(props.data()), EVENT_TRACE_CONTROL_STOP);
        session_ = 0;
    }
    if (trace_) {
        CloseTrace(trace_);
        trace_ = 0;
    }
    if (thread_.joinable()) thread_.join();
}

std::vector<double> EtwPresentTrace::take() {
    std::lock_guard lk(mu_);
    std::vector<double> v;
    v.swap(times_);
    return v;
}

}  // namespace vb
