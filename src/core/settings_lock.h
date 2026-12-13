// SPDX-License-Identifier: GPL-3.0-or-later
// Backs up a game's settings file, swaps in a benchmark profile read-only for the run, and restores it afterwards.
// The backup sits next to the file (<file>.vicebench-backup, or <file>.vicebench-absent when there was no file),
// so a crashed run is put right by the next one.
#pragma once
#include <filesystem>
#include <string>

namespace vb {

class SettingsLock {
public:
    // Puts back a backup a previous run left behind. Returns false with err set if that fails.
    static bool recover_stale(const std::filesystem::path& settings, std::string& log, std::string& err);
    // Backs up `settings`, copies `profile` over it (keeps the current contents when profile is empty) and marks it
    // read-only.
    bool apply(const std::filesystem::path& settings, const std::filesystem::path& profile, std::string& err);
    // Restores the original bytes and attributes and removes the backup. Safe to call more than once.
    bool restore(std::string& err);
    bool active() const { return active_; }

    static std::filesystem::path backup_path(const std::filesystem::path& s) { return s.string() + ".vicebench-backup"; }
    static std::filesystem::path absent_path(const std::filesystem::path& s) { return s.string() + ".vicebench-absent"; }

private:
    std::filesystem::path settings_;
    bool active_ = false;
};

bool files_equal(const std::filesystem::path& a, const std::filesystem::path& b);

}  // namespace vb
