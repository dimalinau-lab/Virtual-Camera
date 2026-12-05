#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <winhttp.h>
#include <string>
#include <atomic>
#include <mutex>
#include <filesystem>
#include "version.hpp"

struct UpdateInfo {
    std::string current_version = VIRTUALCAM_VERSION;
    std::string latest_version;
    std::string release_name;
    std::string release_notes;
    std::string download_url;
    std::string html_url;
    std::string expected_sha256;
    int64_t file_size = 0;
    bool update_available = false;

    // Состояние: "idle", "checking", "available", "up_to_date", "downloading", "ready", "error"
    std::string status = "idle";
    std::string error_message;
    int progress = 0; // 0..100
    int64_t downloaded_bytes = 0;
    std::string downloaded_file_path;
    bool is_zip_package = false;
    bool post_update_notice_pending = false;
    bool pending_browser_restart = false;
    std::string local_release_notes;
};

class UpdateManager {
public:
    static UpdateManager& instance();

    static std::string readInstalledDriverVersion(const std::filesystem::path& dllPath);
    static bool applyPendingDriverAndCleanup(const std::filesystem::path& appDir);
    static void cleanupPreviousUpdate();
    static void refreshSystemIconsAndShortcuts();

    UpdateInfo getInfo();
    void ackPostUpdateNotice();
    std::string getStatusJson();

    void checkForUpdatesAsync(bool force = false);
    bool startDownloadAsync();
    bool installAndQuit();

    static std::string computeFileSha256(const std::filesystem::path& filePath);
    static std::string parseSha256Sums(const std::string& sumsContent, const std::string& assetFilename);
    static std::string unescapeJsonString(const std::string& raw);

private:
    UpdateManager() = default;
    ~UpdateManager() = default;

    std::mutex m_mutex;
    UpdateInfo m_info;
    std::atomic<bool> m_isChecking{ false };
    std::atomic<bool> m_isDownloading{ false };

    static std::string escapeJson(const std::string& in);
    static bool isAllowedGitHubHost(const std::wstring& hostRaw);
    static bool crackHttpsUrl(const std::wstring& url, std::wstring& outHost, std::wstring& outPath, INTERNET_PORT& outPort);

    void performCheck(bool force);
    bool fetchHttpsJson(const std::wstring& host, const std::wstring& path, std::string& outBody);
    bool fetchHttpsText(const std::string& url, std::string& outBody);
    void performDownload(const std::string& url, const std::string& expectedSha256, int64_t expectedSize, bool isZip);
};
