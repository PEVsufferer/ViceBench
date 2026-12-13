// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_process.h"

#include <dwmapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>

#pragma comment(lib, "dwmapi.lib")

namespace vb {

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

namespace {
ULONGLONG creation_time(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c{}, e{}, k{}, u{};
    ULONGLONG t = 0;
    if (GetProcessTimes(h, &c, &e, &k, &u)) t = (static_cast<ULONGLONG>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
    CloseHandle(h);
    return t;
}
}  // namespace

bool launch_game(const std::wstring& exe, const std::wstring& args, Launched& out, std::string& err) {
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE;  // never steal focus from whatever the user is doing
    PROCESS_INFORMATION pi{};
    const std::wstring cwd = std::filesystem::path(exe).parent_path().wstring();
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd.empty() ? nullptr : cwd.c_str(),
                        &si, &pi)) {
        err = "cannot start " + narrow(exe) + " (Win32 error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    CloseHandle(pi.hThread);
    out.process = pi.hProcess;
    out.pid = pi.dwProcessId;
    out.start_filetime = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    return true;
}

std::vector<DWORD> game_processes(const Launched& l, const std::wstring& extra_name) {
    std::multimap<DWORD, DWORD> children;
    std::vector<DWORD> named;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof pe;
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            children.insert({pe.th32ParentProcessID, pe.th32ProcessID});
            if (!extra_name.empty() && !_wcsicmp(pe.szExeFile, extra_name.c_str())) named.push_back(pe.th32ProcessID);
        }
        CloseHandle(snap);
    }
    std::vector<DWORD> out;
    std::set<DWORD> seen;
    auto ours = [&](DWORD pid) { return creation_time(pid) >= l.start_filetime; };  // guards against PID reuse
    std::vector<DWORD> todo{l.pid};
    while (!todo.empty()) {
        const DWORD p = todo.back();
        todo.pop_back();
        if (!seen.insert(p).second) continue;
        if (p != l.pid && !ours(p)) continue;
        // The launched pid itself only while our handle says it is running (an exited pid may be reused).
        if (p != l.pid || WaitForSingleObject(l.process, 0) == WAIT_TIMEOUT) out.push_back(p);
        for (auto [a, b] = children.equal_range(p); a != b; ++a) todo.push_back(a->second);
    }
    for (DWORD p : named)
        if (!seen.count(p) && ours(p)) {
            seen.insert(p);
            out.push_back(p);
        }
    return out;
}

GameWindow find_game_window(const std::vector<DWORD>& pids) {
    struct Ctx { const std::vector<DWORD>* pids; GameWindow best; LONG area = 0; } ctx{&pids, {}, 0};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (std::find(c->pids->begin(), c->pids->end(), pid) == c->pids->end()) return TRUE;
            if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return TRUE;
            RECT r{};
            if (IsIconic(h)) {
                WINDOWPLACEMENT wp{sizeof wp};
                GetWindowPlacement(h, &wp);
                r = wp.rcNormalPosition;
            } else {
                GetWindowRect(h, &r);
            }
            const LONG w = r.right - r.left, ht = r.bottom - r.top;
            if (w < 320 || ht < 200 || w * ht <= c->area) return TRUE;
            c->area = w * ht;
            c->best.hwnd = h;
            c->best.pid = pid;
            wchar_t t[256] = {};
            GetWindowTextW(h, t, 256);
            c->best.title = t;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

std::vector<std::string> close_game(const Launched& l, const std::wstring& extra_name, DWORD grace_ms) {
    std::vector<std::string> log;
    const std::vector<DWORD> pids = game_processes(l, extra_name);
    struct Ctx { const std::vector<DWORD>* pids; } ctx{&pids};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (std::find(c->pids->begin(), c->pids->end(), pid) != c->pids->end()) PostMessageW(h, WM_CLOSE, 0, 0);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    const ULONGLONG deadline = GetTickCount64() + grace_ms;
    for (DWORD pid : pids) {
        HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (!h) continue;
        const ULONGLONG now = GetTickCount64();
        const DWORD wait = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
        if (WaitForSingleObject(h, wait) == WAIT_TIMEOUT) {
            TerminateProcess(h, 1);
            WaitForSingleObject(h, 5000);
            log.push_back("pid " + std::to_string(pid) + " did not close in time; terminated");
        } else {
            log.push_back("pid " + std::to_string(pid) + " closed");
        }
        CloseHandle(h);
    }
    return log;
}

}  // namespace vb
