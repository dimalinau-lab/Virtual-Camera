#pragma once

#include <windows.h>
#include <shlobj.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <string>

inline std::filesystem::path getVirtualCamLogPath() {
    std::filesystem::path baseDir;
    wchar_t* localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        baseDir = std::filesystem::path(localAppData) / L"VirtualCamNative" / L"logs";
        CoTaskMemFree(localAppData);
    } else {
        wchar_t tempDir[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tempDir) > 0) {
            baseDir = std::filesystem::path(tempDir) / L"VirtualCamNative" / L"logs";
        } else {
            baseDir = std::filesystem::current_path();
        }
    }
    return baseDir / L"virtualcam.log";
}

inline void logDebug(const std::string& msg) {
    static std::mutex s_logMutex;
    static std::filesystem::path s_logPath;
    static std::ofstream s_ofs;
    static uintmax_t s_writtenBytes = 0;
    static bool s_dirReady = false;
    constexpr uintmax_t kMaxLogBytes = 2u * 1024u * 1024u; // 2 MiB

    std::lock_guard<std::mutex> lock(s_logMutex);
    std::error_code ec;
    if (s_logPath.empty()) {
        s_logPath = getVirtualCamLogPath();
    }
    if (!s_dirReady) {
        std::filesystem::create_directories(s_logPath.parent_path(), ec);
        if (std::filesystem::exists(s_logPath, ec)) {
            auto sz = std::filesystem::file_size(s_logPath, ec);
            if (!ec) s_writtenBytes = sz;
        }
        s_dirReady = true;
    }

    if (s_writtenBytes >= kMaxLogBytes) {
        if (s_ofs.is_open()) s_ofs.close();
        std::filesystem::path backup = s_logPath;
        backup += L".1";
        std::filesystem::remove(backup, ec);
        std::filesystem::rename(s_logPath, backup, ec);
        s_writtenBytes = 0;
    }

    if (!s_ofs.is_open()) {
        s_ofs.open(s_logPath, std::ios::app);
        if (!s_ofs.is_open()) return;
    }

    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    auto timer = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &timer);
    s_ofs << std::put_time(&tm, "%H:%M:%S") << "." << std::setfill('0') << std::setw(3) << ms.count() << " " << msg << "\n";
    s_ofs.flush();
    s_writtenBytes += msg.size() + 14;
}
