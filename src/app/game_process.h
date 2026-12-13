// SPDX-License-Identifier: GPL-3.0-or-later
// Launching the game without taking focus, finding its window, and shutting it down again.
#pragma once
#include <windows.h>

#include <string>
#include <vector>

namespace vb {

struct Launched {
    HANDLE process = nullptr;
    DWORD pid = 0;
    ULONGLONG start_filetime = 0;  // processes created before this are never ours
};

bool launch_game(const std::wstring& exe, const std::wstring& args, Launched& out, std::string& err);

// The launched process, its descendants, and processes named `extra_name` started after the launch.
std::vector<DWORD> game_processes(const Launched& l, const std::wstring& extra_name);

struct GameWindow { HWND hwnd = nullptr; DWORD pid = 0; std::wstring title; };
// Largest visible, uncloaked top-level window of those processes (at least 320x200).
GameWindow find_game_window(const std::vector<DWORD>& pids);

// WM_CLOSE to every window of those processes, wait up to grace_ms, then TerminateProcess what is left.
// Returns a line per process for the log.
std::vector<std::string> close_game(const Launched& l, const std::wstring& extra_name, DWORD grace_ms);

std::string narrow(const std::wstring& w);
std::wstring widen(const std::string& s);

}  // namespace vb
