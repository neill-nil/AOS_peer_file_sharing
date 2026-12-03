#pragma once
#include <functional>
#include <string>
#include <vector>

// Hooks into the tracker connection (implemented in main.cpp).
struct DownloadHooks {
    // fresh list of online peers ("ip:port") for a file, excluding ourselves
    std::function<std::vector<std::string>(const std::string &group, const std::string &file)> refresh_peers;
    // tell the tracker we now hold pieces of this file (we become a seeder)
    std::function<void(const std::string &group, const std::string &file)> announce;
    // undo announce after a failed download
    std::function<void(const std::string &group, const std::string &file)> withdraw;
};

void dm_init(const DownloadHooks &hooks);

// Starts the download on background threads and returns immediately with a
// status line (starting with "ERROR" if it could not be started).
std::string start_download(const std::string &group, const std::string &file, const std::string &dest,
                           long long size, const std::vector<std::string> &piece_hashes,
                           const std::string &file_hash, const std::vector<std::string> &peers);

bool download_running(const std::string &group, const std::string &file);

// [D] [group] file  progress   - downloading
// [C] [group] file             - completed (SHA1 verified)
// [F] [group] file  reason     - failed
void show_downloads();
