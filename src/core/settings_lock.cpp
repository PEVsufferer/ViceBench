// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings_lock.h"

#include <windows.h>

#include <fstream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;

namespace vb {
namespace {
void clear_readonly(const fs::path& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
        SetFileAttributesW(p.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
}
std::string last_error(const char* what, const fs::path& p) {
    return std::string(what) + " " + p.string() + " (Win32 error " + std::to_string(GetLastError()) + ")";
}
std::vector<char> read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
// Restores from whichever backup exists next to `settings`; true when there was none.
bool restore_from_backup(const fs::path& settings, std::string& err) {
    const fs::path bak = SettingsLock::backup_path(settings), absent = SettingsLock::absent_path(settings);
    std::error_code ec;
    if (fs::exists(absent, ec)) {
        clear_readonly(settings);
        if (fs::exists(settings, ec) && !DeleteFileW(settings.c_str())) {
            err = last_error("cannot delete", settings);
            return false;
        }
        DeleteFileW(absent.c_str());
        return true;
    }
    if (!fs::exists(bak, ec)) return true;
    clear_readonly(settings);
    // CopyFileW also copies the attributes, so a file that was read-only before the run stays that way.
    if (!CopyFileW(bak.c_str(), settings.c_str(), FALSE)) {
        err = last_error("cannot restore", settings);
        return false;
    }
    if (!files_equal(bak, settings)) {
        err = "restored " + settings.string() + " does not match its backup; backup kept at " + bak.string();
        return false;
    }
    clear_readonly(bak);
    DeleteFileW(bak.c_str());
    return true;
}
}  // namespace

bool files_equal(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (!fs::exists(a, ec) || !fs::exists(b, ec)) return false;
    return read_all(a) == read_all(b);
}

bool SettingsLock::recover_stale(const fs::path& settings, std::string& log, std::string& err) {
    std::error_code ec;
    if (!fs::exists(backup_path(settings), ec) && !fs::exists(absent_path(settings), ec)) return true;
    log = "restored " + settings.string() + " from a backup left by an earlier run";
    return restore_from_backup(settings, err);
}

bool SettingsLock::apply(const fs::path& settings, const fs::path& profile, std::string& err) {
    std::error_code ec;
    if (!profile.empty() && !fs::is_regular_file(profile, ec)) {
        err = "settings profile not found: " + profile.string();
        return false;
    }
    const bool existed = fs::exists(settings, ec);
    if (!existed && profile.empty()) {
        err = "settings file not found and no profile to create it from: " + settings.string();
        return false;
    }
    if (existed) {
        if (!CopyFileW(settings.c_str(), backup_path(settings).c_str(), TRUE)) {
            err = last_error("cannot back up", settings);
            return false;
        }
    } else {
        std::ofstream(absent_path(settings)) << "ViceBench: " << settings.string() << " did not exist before the run\n";
    }
    settings_ = settings;
    active_ = true;
    if (!profile.empty()) {
        clear_readonly(settings);
        if (!CopyFileW(profile.c_str(), settings.c_str(), FALSE)) {
            err = last_error("cannot apply profile to", settings);
            return false;  // caller still calls restore()
        }
    }
    const DWORD a = GetFileAttributesW(settings.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !SetFileAttributesW(settings.c_str(), a | FILE_ATTRIBUTE_READONLY)) {
        err = last_error("cannot mark read-only", settings);
        return false;
    }
    return true;
}

bool SettingsLock::restore(std::string& err) {
    if (!active_) return true;
    if (!restore_from_backup(settings_, err)) return false;
    active_ = false;
    return true;
}

}  // namespace vb
