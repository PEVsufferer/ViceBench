// SPDX-License-Identifier: GPL-3.0-or-later
#include "cache_watch.h"

#include <cstdlib>

namespace fs = std::filesystem;

namespace vb {

std::vector<fs::path> CacheWatch::default_dirs() {
    std::vector<fs::path> v;
    wchar_t* la = nullptr;
    size_t n = 0;
    if (_wdupenv_s(&la, &n, L"LOCALAPPDATA") || !la) return v;
    const fs::path base = la;
    free(la);
    for (const wchar_t* d : {L"NVIDIA\\DXCache", L"AMD\\DxCache", L"AMD\\DxcCache", L"D3DSCache", L"Intel\\ShaderCache"})
        v.push_back(base / d);
    return v;
}

std::vector<fs::path> CacheWatch::start(const std::vector<fs::path>& dirs) {
    std::vector<fs::path> ok;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const double freq = static_cast<double>(f.QuadPart);
    for (const fs::path& d : dirs) {
        HANDLE h = CreateFileW(d.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        ok.push_back(d);
        auto* w = new W{h, {}};
        w->th = std::thread([this, h, freq] {
            alignas(DWORD) BYTE buf[16 * 1024];
            OVERLAPPED ov{};
            ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            while (!stop_) {
                ResetEvent(ov.hEvent);
                if (!ReadDirectoryChangesW(h, buf, sizeof buf, TRUE,
                                           FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                           nullptr, &ov, nullptr))
                    break;
                while (!stop_ && WaitForSingleObject(ov.hEvent, 200) == WAIT_TIMEOUT) {}
                DWORD got = 0;
                if (stop_) {
                    CancelIoEx(h, &ov);
                    GetOverlappedResult(h, &ov, &got, TRUE);
                    break;
                }
                if (!GetOverlappedResult(h, &ov, &got, FALSE)) break;
                LARGE_INTEGER c;
                QueryPerformanceCounter(&c);
                last_ = static_cast<double>(c.QuadPart) / freq;
            }
            CloseHandle(ov.hEvent);
        });
        w_.push_back(w);
    }
    return ok;
}

void CacheWatch::stop() {
    stop_ = true;
    for (W* w : w_) {
        if (w->th.joinable()) w->th.join();
        CloseHandle(w->dir);
        delete w;
    }
    w_.clear();
}

}  // namespace vb
