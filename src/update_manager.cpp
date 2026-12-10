#include "update_manager.hpp"
#include "config_manager.hpp"

#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <regex>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

std::filesystem::path getUpdateStagingRoot() {
    std::error_code ec;
    wchar_t localAppData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData)) && localAppData[0] != L'\0') {
        std::filesystem::path root = std::filesystem::path(localAppData) / L"VirtualCamNative" / L"update_staging";
        std::filesystem::create_directories(root, ec);
        if (!ec) return root;
    }
    wchar_t tempDir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempDir);
    std::filesystem::path fallback = std::filesystem::path(tempDir) / L"VirtualCamNative_Staging";
    std::filesystem::create_directories(fallback, ec);
    return fallback;
}

std::wstring escapePowerShellSingleQuoted(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t ch : s) {
        if (ch == L'\'') out += L"''";
        else out.push_back(ch);
    }
    return out;
}

std::wstring base64EncodeUtf16Le(const std::wstring& text) {
    static constexpr wchar_t kB64[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.data());
    const size_t len = text.size() * sizeof(wchar_t);
    std::wstring out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(bytes[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(bytes[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(bytes[i + 2]);
        out.push_back(kB64[(v >> 18) & 0x3F]);
        out.push_back(kB64[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kB64[(v >> 6) & 0x3F] : L'=');
        out.push_back((i + 2 < len) ? kB64[v & 0x3F] : L'=');
    }
    return out;
}

} // namespace

UpdateManager& UpdateManager::instance() {
    static UpdateManager s_instance;
    return s_instance;
}

std::string UpdateManager::readInstalledDriverVersion(const std::filesystem::path& dllPath) {
    std::error_code ec;
    if (dllPath.empty() || !std::filesystem::exists(dllPath, ec)) return "";
    HMODULE hMod = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hMod) return "";
    using GetVerFn = const char* (__stdcall*)();
    auto fn = reinterpret_cast<GetVerFn>(GetProcAddress(hMod, "GetVirtualCamDriverVersion"));
    std::string ver;
    if (fn) {
        const char* raw = fn();
        if (raw) ver = raw;
    }
    FreeLibrary(hMod);
    return ver;
}

bool UpdateManager::applyPendingDriverAndCleanup(const std::filesystem::path& appDir) {
    std::error_code ec;
    if (appDir.empty() || !std::filesystem::exists(appDir, ec)) return false;

    bool appliedPending = false;
    const std::filesystem::path activeDll = appDir / L"VirtualCam.dll";
    const std::filesystem::path legacyDll = appDir / L"NativeMFVirtualCam.dll";
    const std::wstring tickStr = std::to_wstring(GetTickCount64());

    auto applyPendingDll = [&](const wchar_t* dllFileName) {
        const std::filesystem::path targetDll = appDir / dllFileName;
        const std::filesystem::path pendingPath = appDir / (std::wstring(dllFileName) + L".pending");
        if (!std::filesystem::exists(pendingPath, ec)) return;

        if (std::filesystem::exists(targetDll, ec)) {
            if (!DeleteFileW(targetDll.c_str())) {
                std::filesystem::path oldBackup = appDir / (std::wstring(dllFileName) + L"." + tickStr + L".old");
                if (MoveFileExW(targetDll.c_str(), oldBackup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    MoveFileExW(oldBackup.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                }
            }
        }
        if (MoveFileExW(pendingPath.c_str(), targetDll.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            appliedPending = true;
        }
    };

    applyPendingDll(L"VirtualCam.dll");
    applyPendingDll(L"VirtualCam32.dll");

    if (std::filesystem::exists(activeDll, ec) && std::filesystem::exists(legacyDll, ec)) {
        if (!DeleteFileW(legacyDll.c_str())) {
            std::filesystem::path legacyBackup = appDir / (L"NativeMFVirtualCam.dll." + tickStr + L".old");
            if (MoveFileExW(legacyDll.c_str(), legacyBackup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                MoveFileExW(legacyBackup.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            }
        }
    }

    for (const auto& entry : std::filesystem::directory_iterator(appDir, ec)) {
        if (!entry.is_directory(ec)) {
            std::wstring fname = entry.path().filename().wstring();
            if (fname.find(L".old") != std::wstring::npos) {
                std::filesystem::remove(entry.path(), ec);
            }
        }
    }
    return appliedPending;
}

void UpdateManager::cleanupPreviousUpdate() {
    wchar_t exePathBuf[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH)) return;

    std::filesystem::path appDir = std::filesystem::path(exePathBuf).parent_path();
    std::error_code ec;
    applyPendingDriverAndCleanup(appDir);
    std::filesystem::remove_all(appDir / "_update", ec);
    std::filesystem::remove(appDir / "apply_update.bat", ec);
    std::filesystem::remove(appDir / "apply_update.log", ec);
    std::filesystem::remove(appDir / "VirtualCam.exe.download", ec);
    std::filesystem::remove(appDir / "VirtualCamNative.exe.download", ec);
    std::filesystem::remove(appDir / "run_err.txt", ec);
    std::filesystem::remove(appDir / "run_out.txt", ec);
    std::filesystem::remove(appDir / "stderr.txt", ec);
    std::filesystem::remove(appDir / "stdout.txt", ec);
    bool didJustUpdate = std::filesystem::exists(appDir / "update_success_marker.txt", ec);
    std::filesystem::remove(appDir / "update_success_marker.txt", ec);

    bool hasLockedOld = false;
    for (const auto& entry : std::filesystem::directory_iterator(appDir, ec)) {
        if (!entry.is_directory(ec) && entry.path().filename().wstring().find(L".old") != std::wstring::npos) {
            hasLockedOld = true;
            break;
        }
    }

    std::string localNotes;
    std::filesystem::path notesPath = appDir / "RELEASE_NOTES.md";
    if (std::filesystem::exists(notesPath, ec)) {
        std::ifstream nf(notesPath, std::ios::binary);
        if (nf.is_open()) {
            std::ostringstream nss;
            nss << nf.rdbuf();
            localNotes = nss.str();
            if (localNotes.size() > 16384) localNotes.resize(16384);
        }
    }

    {
        auto& inst = instance();
        std::lock_guard<std::mutex> lock(inst.m_mutex);
        inst.m_info.post_update_notice_pending = didJustUpdate;
        inst.m_info.pending_browser_restart = hasLockedOld;
        if (!localNotes.empty()) {
            inst.m_info.local_release_notes = std::move(localNotes);
        }
    }

    std::filesystem::path ffmpegDir = appDir / "ffmpeg";
    std::filesystem::path adbDir = appDir / "adb";
    std::filesystem::path webDir = appDir / "web";

    if (std::filesystem::exists(appDir / "avcodec-63.dll", ec) || std::filesystem::exists(appDir / "ffmpeg.exe", ec)) {
        std::filesystem::create_directories(ffmpegDir, ec);
        for (const auto& entry : std::filesystem::directory_iterator(appDir, ec)) {
            if (entry.is_regular_file(ec)) {
                std::wstring fn = entry.path().filename().wstring();
                if (fn.rfind(L"av", 0) == 0 || fn.rfind(L"sw", 0) == 0 || fn == L"ffmpeg.exe" || fn == L"ffplay.exe" || fn == L"ffprobe.exe") {
                    std::error_code moveEc;
                    std::filesystem::copy(entry.path(), ffmpegDir / entry.path().filename(), std::filesystem::copy_options::overwrite_existing, moveEc);
                    std::filesystem::remove(entry.path(), ec);
                }
            }
        }
    }

    if (std::filesystem::exists(appDir / "adb.exe", ec) || std::filesystem::exists(appDir / "AdbWinApi.dll", ec)) {
        std::filesystem::create_directories(adbDir, ec);
        for (const char* name : { "adb.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll" }) {
            std::filesystem::path src = appDir / name;
            if (std::filesystem::exists(src, ec)) {
                std::error_code moveEc;
                std::filesystem::copy(src, adbDir / name, std::filesystem::copy_options::overwrite_existing, moveEc);
                std::filesystem::remove(src, ec);
            }
        }
    }

    if (std::filesystem::exists(appDir / "index.html", ec) || std::filesystem::exists(appDir / "index3.html", ec) || std::filesystem::exists(appDir / "translations.js", ec)) {
        std::filesystem::create_directories(webDir, ec);
        for (const char* name : { "index.html", "index2.html", "index3.html", "index4.html", "tailwind.min.js", "anime.min.js", "translations.js", "app_core.js" }) {
            std::filesystem::path src = appDir / name;
            if (std::filesystem::exists(src, ec)) {
                std::error_code moveEc;
                std::filesystem::copy(src, webDir / name, std::filesystem::copy_options::overwrite_existing, moveEc);
                std::filesystem::remove(src, ec);
            }
        }
    }

    if (std::filesystem::exists(appDir / "web", ec)) {
        for (const char* name : { "index.html", "index2.html", "index3.html", "index4.html", "tailwind.min.js", "anime.min.js", "translations.js", "app_core.js" }) {
            std::filesystem::remove(appDir / name, ec);
        }
    }
    if (std::filesystem::exists(appDir / "adb", ec)) {
        std::filesystem::remove(appDir / "adb.exe", ec);
        std::filesystem::remove(appDir / "AdbWinApi.dll", ec);
        std::filesystem::remove(appDir / "AdbWinUsbApi.dll", ec);
    }
    if (std::filesystem::exists(appDir / "ffmpeg", ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(appDir, ec)) {
            if (entry.is_regular_file(ec)) {
                std::wstring fn = entry.path().filename().wstring();
                if (fn.rfind(L"av", 0) == 0 || fn.rfind(L"sw", 0) == 0 || fn == L"ffmpeg.exe" || fn == L"ffplay.exe" || fn == L"ffprobe.exe") {
                    std::filesystem::remove(entry.path(), ec);
                }
            }
        }
    }

    if (std::filesystem::exists(appDir / "VirtualCam.exe", ec)) {
        std::error_code copyEc;
        std::filesystem::copy(appDir / "VirtualCam.exe", appDir / "VirtualCamNative.exe", std::filesystem::copy_options::overwrite_existing, copyEc);
    }

    wchar_t tempDir[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tempDir)) {
        std::filesystem::remove_all(std::filesystem::path(tempDir) / "VirtualCam_Update", ec);
        std::filesystem::remove(std::filesystem::path(tempDir) / "VirtualCam_Update.zip", ec);
        std::filesystem::remove(std::filesystem::path(tempDir) / "VirtualCam_Update.exe", ec);
        std::filesystem::remove_all(std::filesystem::path(tempDir) / "VirtualCamNative_Update", ec);
        std::filesystem::remove(std::filesystem::path(tempDir) / "VirtualCamNative_Update.zip", ec);
        std::filesystem::remove(std::filesystem::path(tempDir) / "VirtualCamNative_Update.exe", ec);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);

    if (didJustUpdate) {
        refreshSystemIconsAndShortcuts();
    }
}

void UpdateManager::refreshSystemIconsAndShortcuts() {
    std::error_code ec;
    wchar_t exePathBuf[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH)) return;
    std::filesystem::path currentExe(exePathBuf);
    std::filesystem::path appDir = currentExe.parent_path();
    std::filesystem::path iconPath = appDir / "icon.ico";
    if (!std::filesystem::exists(iconPath, ec)) {
        iconPath = currentExe;
    }

    wchar_t userDesktop[MAX_PATH] = { 0 }, commonDesktop[MAX_PATH] = { 0 };
    wchar_t userPrograms[MAX_PATH] = { 0 }, commonPrograms[MAX_PATH] = { 0 };
    SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, userDesktop);
    SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY, nullptr, 0, commonDesktop);
    SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, 0, userPrograms);
    SHGetFolderPathW(nullptr, CSIDL_COMMON_PROGRAMS, nullptr, 0, commonPrograms);

    std::vector<std::filesystem::path> searchDirs = {
        userDesktop, commonDesktop, userPrograms, commonPrograms
    };

    IShellLinkW* psl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&psl))) {
        IPersistFile* ppf = nullptr;
        if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, (void**)&ppf))) {
            for (const auto& dir : searchDirs) {
                if (dir.empty() || !std::filesystem::exists(dir, ec)) continue;
                for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (entry.is_regular_file(ec) && entry.path().extension() == L".lnk") {
                        std::wstring filename = entry.path().filename().wstring();
                        if (filename.find(L"VirtualCam") != std::wstring::npos &&
                            filename.find(L"Uninstall") == std::wstring::npos &&
                            filename.find(L"Деинстал") == std::wstring::npos) {
                            if (SUCCEEDED(ppf->Load(entry.path().c_str(), STGM_READWRITE))) {
                                wchar_t target[MAX_PATH] = { 0 };
                                psl->GetPath(target, MAX_PATH, nullptr, 0);
                                if (std::wstring(target).find(L"VirtualCam") != std::wstring::npos) {
                                    psl->SetIconLocation(iconPath.c_str(), 0);
                                    psl->SetPath(currentExe.c_str());
                                    psl->SetWorkingDirectory(appDir.c_str());
                                    ppf->Save(entry.path().c_str(), TRUE);
                                    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, entry.path().c_str(), NULL);
                                }
                            }
                        }
                    }
                }
            }
            ppf->Release();
        }
        psl->Release();
    }

    wchar_t localAppData[MAX_PATH] = { 0 };
    if (SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData) == S_OK) {
        std::filesystem::path explorerCache = std::filesystem::path(localAppData) / "Microsoft" / "Windows" / "Explorer";
        if (std::filesystem::exists(explorerCache, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(explorerCache, ec)) {
                std::wstring name = entry.path().filename().wstring();
                if (name.rfind(L"iconcache_", 0) == 0 && name.find(L".db") != std::wstring::npos) {
                    std::filesystem::remove(entry.path(), ec);
                }
            }
        }
        std::filesystem::remove(std::filesystem::path(localAppData) / "IconCache.db", ec);
    }

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{ sizeof(pe) };
        if (Process32FirstW(hSnap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"StartMenuExperienceHost.exe") == 0) {
                    HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (hProc) {
                        TerminateProcess(hProc, 0);
                        CloseHandle(hProc);
                    }
                }
            } while (Process32NextW(hSnap, &pe));
        }
        CloseHandle(hSnap);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
}

UpdateInfo UpdateManager::getInfo() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_info;
}

void UpdateManager::ackPostUpdateNotice() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_info.post_update_notice_pending = false;
    m_info.pending_browser_restart = false;
}

std::string UpdateManager::getStatusJson() {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string& effectiveNotes = !m_info.release_notes.empty() ? m_info.release_notes : m_info.local_release_notes;
    std::ostringstream ss;
    ss << "{"
       << "\"status\":\"" << m_info.status << "\","
       << "\"current_version\":\"" << m_info.current_version << "\","
       << "\"latest_version\":\"" << escapeJson(m_info.latest_version) << "\","
       << "\"release_name\":\"" << escapeJson(m_info.release_name) << "\","
       << "\"release_notes\":\"" << escapeJson(effectiveNotes) << "\","
       << "\"download_url\":\"" << escapeJson(m_info.download_url) << "\","
       << "\"html_url\":\"" << escapeJson(m_info.html_url) << "\","
       << "\"file_size\":" << m_info.file_size << ","
       << "\"total_bytes\":" << m_info.file_size << ","
       << "\"is_zip_package\":" << (m_info.is_zip_package ? "true" : "false") << ","
       << "\"update_available\":" << (m_info.update_available ? "true" : "false") << ","
       << "\"post_update_notice_pending\":" << (m_info.post_update_notice_pending ? "true" : "false") << ","
       << "\"pending_browser_restart\":" << (m_info.pending_browser_restart ? "true" : "false") << ","
       << "\"progress\":" << m_info.progress << ","
       << "\"downloaded_bytes\":" << m_info.downloaded_bytes << ","
       << "\"error_message\":\"" << escapeJson(m_info.error_message) << "\""
       << "}";
    return ss.str();
}

void UpdateManager::checkForUpdatesAsync(bool force) {
    if (m_isChecking.exchange(true)) return;

    std::thread([this, force]() {
        performCheck(force);
        m_isChecking.store(false);
    }).detach();
}

bool UpdateManager::startDownloadAsync() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_info.download_url.empty() || m_isDownloading.load()) {
        return false;
    }

    m_isDownloading.store(true);
    m_info.status = "downloading";
    m_info.progress = 0;
    m_info.downloaded_bytes = 0;
    m_info.error_message.clear();

    std::string url = m_info.download_url;
    std::string expectedSha = m_info.expected_sha256;
    int64_t expectedSize = m_info.file_size;
    bool isZip = m_info.is_zip_package;

    std::thread([this, url, expectedSha, expectedSize, isZip]() {
        performDownload(url, expectedSha, expectedSize, isZip);
        m_isDownloading.store(false);
    }).detach();

    return true;
}

bool UpdateManager::installAndQuit() {
    wchar_t exePathBuf[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH)) return false;
    std::filesystem::path currentExe(exePathBuf);
    std::filesystem::path appDir = currentExe.parent_path();
    DWORD currentPid = GetCurrentProcessId();
    std::error_code ec;

    std::filesystem::path stagingRoot = getUpdateStagingRoot();
    std::filesystem::path stagedDir = stagingRoot / L"VirtualCam_Update";
    std::filesystem::path scriptPath = stagingRoot / (L"vcn_apply_update_" + std::to_wstring(currentPid) + L".cmd");

    if (!std::filesystem::exists(stagedDir, ec) || std::filesystem::is_empty(stagedDir, ec)) {
        stagedDir = appDir / "_update";
    }

    auto toUtf8 = [](const std::wstring& w) -> std::string {
        if (w.empty()) return "";
        int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (len <= 0) return "";
        std::vector<char> buf(len);
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, buf.data(), len, nullptr, nullptr);
        return std::string(buf.data());
    };
    auto hasUnsafeCmdChars = [](const std::wstring& w) -> bool {
        return w.find_first_of(L"&|><^\"%!\r\n") != std::wstring::npos;
    };
    if (hasUnsafeCmdChars(stagedDir.wstring()) || hasUnsafeCmdChars(appDir.wstring()) || hasUnsafeCmdChars(currentExe.wstring())) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Недопустимые символы в пути установки";
        return false;
    }
    ConfigManager::instance().save();

    bool needElevation = false;
    std::filesystem::path testFile = appDir / (L"_vcn_perm_" + std::to_wstring(currentPid) + L".tmp");
    {
        std::ofstream testOut(testFile);
        if (testOut.is_open()) {
            testOut.close();
            std::filesystem::remove(testFile, ec);
        } else {
            needElevation = true;
        }
    }

    if (std::filesystem::exists(stagedDir, ec) && !std::filesystem::is_empty(stagedDir, ec)) {
        if (!std::filesystem::exists(stagedDir / "VirtualCam.exe", ec) && !std::filesystem::exists(stagedDir / "VirtualCamNative.exe", ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(stagedDir, ec)) {
                if (entry.is_directory(ec) && (std::filesystem::exists(entry.path() / "VirtualCam.exe", ec) || std::filesystem::exists(entry.path() / "VirtualCamNative.exe", ec))) {
                    for (const auto& sub : std::filesystem::directory_iterator(entry.path(), ec)) {
                        std::error_code copyEc;
                        std::filesystem::copy(sub.path(), stagedDir / sub.path().filename(),
                                              std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, copyEc);
                    }
                    std::filesystem::remove_all(entry.path(), ec);
                    break;
                }
            }
        }

        std::ofstream script(scriptPath, std::ios::binary | std::ios::trunc);
        if (!script.is_open()) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Не удалось создать сценарий обновления";
            return false;
        }

        std::string sPid = std::to_string(currentPid);
        std::string sStage = toUtf8(stagedDir.wstring());
        std::string sApp = toUtf8(appDir.wstring());
        std::string sExe = toUtf8(currentExe.wstring());
        std::string sMarker = toUtf8((appDir / "update_success_marker.txt").wstring());

        script << "@echo off\r\n"
               << "chcp 65001 >nul\r\n"
               << "setlocal enabledelayedexpansion\r\n\r\n"
               << ":wait_loop\r\n"
               << "timeout /t 1 /nobreak >nul\r\n"
               << "tasklist /fi \"pid eq " << sPid << "\" 2>nul | find \"" << sPid << "\" >nul\r\n"
               << "if not errorlevel 1 goto wait_loop\r\n\r\n"
               << "timeout /t 1 /nobreak >nul\r\n\r\n"
               << "if exist \"" << sExe << "\" copy /y \"" << sExe << "\" \"" << sExe << ".old\" >nul 2>&1\r\n\r\n"
               << "for %%d in (\"VirtualCam.dll\" \"VirtualCam32.dll\" \"NativeMFVirtualCam.dll\") do (\r\n"
               << "    if exist \"" << sApp << "\\%%~d\" (\r\n"
               << "        del /f /q \"" << sApp << "\\%%~d\" >nul 2>&1\r\n"
               << "        if exist \"" << sApp << "\\%%~d\" (\r\n"
               << "            ren \"" << sApp << "\\%%~d\" \"%%~d." << sPid << ".old\" >nul 2>&1\r\n"
               << "        )\r\n"
               << "    )\r\n"
               << ")\r\n\r\n"
               << "robocopy \"" << sStage << "\" \"" << sApp << "\" /E /IS /IT /XF VirtualCam.dll VirtualCam32.dll NativeMFVirtualCam.dll /R:5 /W:1 >nul 2>&1\r\n"
               << "if errorlevel 8 (\r\n"
               << "    if exist \"" << sExe << ".old\" copy /y \"" << sExe << ".old\" \"" << sExe << "\" >nul 2>&1\r\n"
               << "    start \"\" \"" << sExe << "\"\r\n"
               << "    (goto) 2>nul & del \"%~f0\"\r\n"
               << ")\r\n"
               << "if exist \"" << sStage << "\\VirtualCam.dll\" (\r\n"
               << "    copy /y \"" << sStage << "\\VirtualCam.dll\" \"" << sApp << "\\VirtualCam.dll\" >nul 2>&1\r\n"
               << "    if errorlevel 1 (\r\n"
               << "        copy /y \"" << sStage << "\\VirtualCam.dll\" \"" << sApp << "\\VirtualCam.dll.pending\" >nul 2>&1\r\n"
               << "    ) else (\r\n"
               << "        regsvr32.exe /s \"" << sApp << "\\VirtualCam.dll\" >nul 2>&1\r\n"
               << "    )\r\n"
               << ")\r\n"
               << "if exist \"" << sStage << "\\VirtualCam32.dll\" (\r\n"
               << "    copy /y \"" << sStage << "\\VirtualCam32.dll\" \"" << sApp << "\\VirtualCam32.dll\" >nul 2>&1\r\n"
               << "    if errorlevel 1 (\r\n"
               << "        copy /y \"" << sStage << "\\VirtualCam32.dll\" \"" << sApp << "\\VirtualCam32.dll.pending\" >nul 2>&1\r\n"
               << "    ) else (\r\n"
               << "        if exist \"%SystemRoot%\\SysWOW64\\regsvr32.exe\" (\r\n"
               << "            \"%SystemRoot%\\SysWOW64\\regsvr32.exe\" /s \"" << sApp << "\\VirtualCam32.dll\" >nul 2>&1\r\n"
               << "        )\r\n"
               << "    )\r\n"
               << ")\r\n"
               << "echo updated > \"" << sMarker << "\"\r\n\r\n"
               << "for %%f in (\"" << sApp << "\\av*.dll\" \"" << sApp << "\\sw*.dll\" \"" << sApp << "\\adb.exe\" \"" << sApp << "\\AdbWin*.dll\" \"" << sApp << "\\ffmpeg.exe\" \"" << sApp << "\\ffplay.exe\" \"" << sApp << "\\ffprobe.exe\" \"" << sApp << "\\index*.html\" \"" << sApp << "\\tailwind.min.js\" \"" << sApp << "\\anime.min.js\" \"" << sApp << "\\translations.js\" \"" << sApp << "\\app_core.js\" \"" << sApp << "\\run_*.txt\" \"" << sApp << "\\std*.txt\") do (\r\n"
               << "    if exist \"%%f\" del /f /q \"%%f\" >nul 2>&1\r\n"
               << ")\r\n\r\n"
               << "if exist \"" << sStage << "\" (\r\n"
               << "    rmdir /s /q \"" << sStage << "\" >nul 2>&1\r\n"
               << ")\r\n\r\n"
               << "ie4uinit.exe -show >nul 2>&1\r\n\r\n"
               << "start \"\" \"" << sExe << "\"\r\n\r\n"
               << "(goto) 2>nul & del \"%~f0\"\r\n";
        script.close();

        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.lpVerb = needElevation ? L"runas" : L"open";
        sei.lpFile = scriptPath.c_str();
        sei.lpParameters = nullptr;
        sei.nShow = SW_HIDE;
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        if (!ShellExecuteExW(&sei)) {
            sei.lpVerb = L"open";
            if (!ShellExecuteExW(&sei)) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_info.status = "error";
                m_info.error_message = "Не удалось запустить сценарий обновления";
                return false;
            }
        }

        std::thread([]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ExitProcess(0);
        }).detach();
        return true;
    }

    std::string path;
    std::string expectedSha;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        path = m_info.downloaded_file_path;
        expectedSha = m_info.expected_sha256;
    }

    if (!path.empty() && std::filesystem::exists(path, ec)) {
        std::filesystem::path dlPath(path);
        if (expectedSha.empty()) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Отсутствует контрольная сумма SHA-256 для проверки файла обновления";
            return false;
        }
        std::string recheckSha = computeFileSha256(dlPath);
        if (recheckSha.empty() || _stricmp(recheckSha.c_str(), expectedSha.c_str()) != 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Контрольная сумма SHA-256 файла обновления не прошла повторную проверку";
            return false;
        }
        if (hasUnsafeCmdChars(dlPath.wstring())) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Недопустимые символы в пути файла обновления";
            return false;
        }
        std::string dlName = dlPath.filename().string();
        bool isSetup = (dlName.find("Setup") != std::string::npos || dlName.find("setup") != std::string::npos);

        std::ofstream script(scriptPath, std::ios::binary | std::ios::trunc);
        if (!script.is_open()) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Не удалось создать сценарий обновления";
            return false;
        }

        std::string sPid = std::to_string(currentPid);
        std::string sDl = toUtf8(dlPath.wstring());
        std::string sExe = toUtf8(currentExe.wstring());
        std::string sMarker = toUtf8((appDir / "update_success_marker.txt").wstring());

        script << "@echo off\r\n"
               << "chcp 65001 >nul\r\n"
               << "setlocal enabledelayedexpansion\r\n\r\n"
               << ":wait_loop\r\n"
               << "timeout /t 1 /nobreak >nul\r\n"
               << "tasklist /fi \"pid eq " << sPid << "\" 2>nul | find \"" << sPid << "\" >nul\r\n"
               << "if not errorlevel 1 goto wait_loop\r\n\r\n"
               << "timeout /t 1 /nobreak >nul\r\n\r\n";

        if (isSetup) {
            script << "start /wait \"\" \"" << sDl << "\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART\r\n"
                   << "if not errorlevel 1 echo updated > \"" << sMarker << "\"\r\n"
                   << "start \"\" \"" << sExe << "\"\r\n";
        } else {
            script << "if exist \"" << sExe << "\" copy /y \"" << sExe << "\" \"" << sExe << ".old\" >nul 2>&1\r\n"
                   << "copy /y \"" << sDl << "\" \"" << sExe << "\" >nul 2>&1\r\n"
                   << "if errorlevel 1 (\r\n"
                   << "    if exist \"" << sExe << ".old\" copy /y \"" << sExe << ".old\" \"" << sExe << "\" >nul 2>&1\r\n"
                   << ") else (\r\n"
                   << "    del \"" << sDl << "\" >nul 2>&1\r\n"
                   << "    echo updated > \"" << sMarker << "\"\r\n"
                   << "    ie4uinit.exe -show >nul 2>&1\r\n"
                   << ")\r\n"
                   << "start \"\" \"" << sExe << "\"\r\n";
        }
        script << "(goto) 2>nul & del \"%~f0\"\r\n";
        script.close();

        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.lpVerb = needElevation ? L"runas" : L"open";
        sei.lpFile = scriptPath.c_str();
        sei.lpParameters = nullptr;
        sei.nShow = SW_HIDE;
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        if (!ShellExecuteExW(&sei)) {
            sei.lpVerb = L"open";
            if (!ShellExecuteExW(&sei)) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_info.status = "error";
                m_info.error_message = "Не удалось запустить сценарий обновления";
                return false;
            }
        }

        std::thread([]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ExitProcess(0);
        }).detach();
        return true;
    }

    return false;
}

std::string UpdateManager::computeFileSha256(const std::filesystem::path& filePath) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) return "";

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return "";
    }

    DWORD hashObjSize = 0, cbData = 0, hashLen = 0;
    if (!BCRYPT_SUCCESS(BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0)) ||
        !BCRYPT_SUCCESS(BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(DWORD), &cbData, 0))) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return "";
    }

    std::vector<UCHAR> hashObj(hashObjSize);
    std::vector<UCHAR> hashDigest(hashLen);
    if (!BCRYPT_SUCCESS(BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize, nullptr, 0, 0))) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return "";
    }

    std::vector<char> buf(65536);
    bool ok = true;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        std::streamsize got = in.gcount();
        if (got > 0) {
            if (!BCRYPT_SUCCESS(BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0))) {
                ok = false;
                break;
            }
        }
    }
    if (ok && !BCRYPT_SUCCESS(BCryptFinishHash(hHash, hashDigest.data(), hashLen, 0))) {
        ok = false;
    }

    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok) return "";

    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(hashLen * 2);
    for (UCHAR b : hashDigest) {
        out.push_back(kHex[(b >> 4) & 0xF]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

std::string UpdateManager::parseSha256Sums(const std::string& sumsContent, const std::string& assetFilename) {
    if (sumsContent.empty() || assetFilename.empty()) return "";
    std::string targetLower = assetFilename;
    std::transform(targetLower.begin(), targetLower.end(), targetLower.begin(), ::tolower);

    std::istringstream iss(sumsContent);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        std::istringstream ls(line);
        std::string hashHex, fileCol;
        if (!(ls >> hashHex >> fileCol)) continue;
        if (hashHex.size() != 64) continue;
        bool validHex = std::all_of(hashHex.begin(), hashHex.end(), [](unsigned char c) {
            return std::isxdigit(c) != 0;
        });
        if (!validHex) continue;

        if (!fileCol.empty() && fileCol[0] == '*') fileCol.erase(0, 1);
        size_t slash = fileCol.find_last_of("/\\");
        std::string baseName = (slash != std::string::npos) ? fileCol.substr(slash + 1) : fileCol;
        std::transform(baseName.begin(), baseName.end(), baseName.begin(), ::tolower);
        if (baseName == targetLower) {
            std::transform(hashHex.begin(), hashHex.end(), hashHex.begin(), ::tolower);
            return hashHex;
        }
    }
    return "";
}

std::string UpdateManager::unescapeJsonString(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            char nxt = raw[++i];
            switch (nxt) {
                case 'n':  out.push_back('\n'); break;
                case 'r':  break;
                case 't':  out.push_back('\t'); break;
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                default:   out.push_back(nxt); break;
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

std::string UpdateManager::escapeJson(const std::string& in) {
    std::ostringstream ss;
    for (char c : in) {
        if (c == '"') ss << "\\\"";
        else if (c == '\\') ss << "\\\\";
        else if (c == '\b') ss << "\\b";
        else if (c == '\f') ss << "\\f";
        else if (c == '\n') ss << "\\n";
        else if (c == '\r') ss << "\\r";
        else if (c == '\t') ss << "\\t";
        else if (static_cast<unsigned char>(c) >= 32) ss << c;
    }
    return ss.str();
}

void UpdateManager::performCheck(bool force) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "checking";
        m_info.error_message.clear();
    }

    int64_t nowSec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    auto cfg = ConfigManager::instance().get();
    if (!force && (nowSec - cfg.last_update_check_ts < 21600) && (cfg.last_update_check_ts != 0)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = m_info.update_available ? "available" : "up_to_date";
        return;
    }

    std::string responseBody;
    if (!fetchHttpsJson(L"api.github.com", L"/repos/dimalinau-lab/Virtual-Camera/releases/latest", responseBody)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Не удалось подключиться к серверу обновлений GitHub";
        return;
    }

    ConfigManager::instance().setLastUpdateCheck(nowSec);

    std::string tagName;
    std::regex reTag("\"tag_name\"\\s*:\\s*\"([^\"]+)\"");
    std::smatch m;
    if (std::regex_search(responseBody, m, reTag)) {
        tagName = unescapeJsonString(m[1].str());
    }

    std::string releaseName;
    std::regex reName("\"name\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"");
    if (std::regex_search(responseBody, m, reName)) {
        releaseName = unescapeJsonString(m[1].str());
    }

    std::string releaseBody;
    std::regex reBody("\"body\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"");
    if (std::regex_search(responseBody, m, reBody)) {
        releaseBody = unescapeJsonString(m[1].str());
    }

    std::string htmlUrl;
    std::regex reHtmlUrl("\"html_url\"\\s*:\\s*\"([^\"]+)\"");
    if (std::regex_search(responseBody, m, reHtmlUrl)) {
        htmlUrl = m[1].str();
    }

    std::string downloadUrl;
    int64_t fileSize = 0;
    bool isZip = false;

    std::regex reZipUrl("\"browser_download_url\"\\s*:\\s*\"([^\"]*VirtualCam[^\"]*\\.zip)\"");
    if (std::regex_search(responseBody, m, reZipUrl)) {
        downloadUrl = m[1].str();
        isZip = true;
    }

    if (downloadUrl.empty()) {
        std::regex reExeUrl("\"browser_download_url\"\\s*:\\s*\"([^\"]*VirtualCam(?:Native)?\\.exe)\"");
        if (std::regex_search(responseBody, m, reExeUrl)) {
            downloadUrl = m[1].str();
            isZip = false;
        }
    }

    if (downloadUrl.empty()) {
        std::regex reAssetUrl("\"browser_download_url\"\\s*:\\s*\"([^\"]*VirtualCam.*Setup[^\"]*\\.exe)\"");
        if (std::regex_search(responseBody, m, reAssetUrl)) {
            downloadUrl = m[1].str();
            isZip = false;
        }
    }

    std::string expectedSha256;
    if (!downloadUrl.empty()) {
        size_t pos = responseBody.find(downloadUrl);
        if (pos != std::string::npos) {
            size_t startPos = (pos > 800) ? (pos - 800) : 0;
            std::string block = responseBody.substr(startPos, 1600);
            std::regex reAssetSize("\"size\"\\s*:\\s*([0-9]+)");
            std::smatch mSize;
            if (std::regex_search(block, mSize, reAssetSize)) {
                try { fileSize = std::stoll(mSize[1].str()); } catch (...) {}
            }
            std::regex reDigest("\"digest\"\\s*:\\s*\"sha256:([0-9a-fA-F]{64})\"");
            std::smatch mDig;
            if (std::regex_search(block, mDig, reDigest)) {
                expectedSha256 = mDig[1].str();
                std::transform(expectedSha256.begin(), expectedSha256.end(), expectedSha256.begin(), ::tolower);
            }
        }

        if (expectedSha256.empty()) {
            std::regex reSumsUrl("\"browser_download_url\"\\s*:\\s*\"([^\"]*SHA256SUMS\\.txt)\"");
            std::smatch mSums;
            if (std::regex_search(responseBody, mSums, reSumsUrl)) {
                std::string sumsBody;
                if (fetchHttpsText(mSums[1].str(), sumsBody)) {
                    size_t slash = downloadUrl.find_last_of('/');
                    std::string assetName = (slash != std::string::npos) ? downloadUrl.substr(slash + 1) : downloadUrl;
                    expectedSha256 = parseSha256Sums(sumsBody, assetName);
                }
            }
        }
    }

    bool newer = false;
    std::string cleanTagName = tagName;
    if (!cleanTagName.empty() && (cleanTagName[0] == 'v' || cleanTagName[0] == 'V')) {
        cleanTagName = cleanTagName.substr(1);
    }

    if (!cleanTagName.empty()) {
        newer = VersionHelper::isNewer(VIRTUALCAM_VERSION, cleanTagName);
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.latest_version = cleanTagName;
        m_info.release_name = releaseName;
        m_info.release_notes = releaseBody;
        m_info.download_url = downloadUrl;
        m_info.html_url = htmlUrl;
        m_info.expected_sha256 = expectedSha256;
        m_info.file_size = fileSize;
        m_info.is_zip_package = isZip;
        m_info.update_available = newer;
        m_info.status = newer ? "available" : "up_to_date";
    }
}

bool UpdateManager::isAllowedGitHubHost(const std::wstring& hostRaw) {
    std::wstring host = hostRaw;
    std::transform(host.begin(), host.end(), host.begin(), ::towlower);
    static const wchar_t* kAllowed[] = {
        L"api.github.com",
        L"github.com",
        L"objects.githubusercontent.com",
        L"release-assets.githubusercontent.com",
        L"github-releases.githubusercontent.com",
        L"codeload.github.com"
    };
    for (const wchar_t* a : kAllowed) {
        std::wstring aw(a);
        if (host == aw) return true;
        if (host.size() > aw.size() + 1 &&
            host[host.size() - aw.size() - 1] == L'.' &&
            host.compare(host.size() - aw.size(), aw.size(), aw) == 0) {
            return true;
        }
    }
    return false;
}

bool UpdateManager::crackHttpsUrl(const std::wstring& url, std::wstring& outHost, std::wstring& outPath, INTERNET_PORT& outPort) {
    URL_COMPONENTS urlComp{};
    urlComp.dwStructSize = sizeof(urlComp);
    wchar_t hostName[256] = { 0 };
    wchar_t urlPath[2048] = { 0 };
    urlComp.lpszHostName = hostName;
    urlComp.dwHostNameLength = 256;
    urlComp.lpszUrlPath = urlPath;
    urlComp.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.length(), 0, &urlComp)) return false;
    if (urlComp.nScheme != INTERNET_SCHEME_HTTPS) return false;
    outHost = hostName;
    outPath = urlPath[0] ? urlPath : L"/";
    outPort = urlComp.nPort ? urlComp.nPort : INTERNET_DEFAULT_HTTPS_PORT;
    return isAllowedGitHubHost(outHost);
}

bool UpdateManager::fetchHttpsJson(const std::wstring& host, const std::wstring& path, std::string& outBody) {
    if (!isAllowedGitHubHost(host)) return false;

    HINTERNET hSession = WinHttpOpen(L"VirtualCamNative-Updater/3.5.0 (Windows NT)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(),
                                           NULL, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    LPCWSTR headers = L"User-Agent: VirtualCamNative-Updater/3.5.0\r\nAccept: application/vnd.github+json\r\n";
    BOOL bResults = WinHttpSendRequest(hRequest, headers, (DWORD)-1L,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);

    if (bResults) {
        bResults = WinHttpReceiveResponse(hRequest, NULL);
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (bResults && (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                          WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
                     statusCode != 200)) {
        bResults = FALSE;
    }

    if (bResults) {
        DWORD dwSize = 0;
        do {
            dwSize = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &dwSize)) break;
            if (dwSize == 0) break;

            std::vector<char> buf(dwSize);
            DWORD dwDownloaded = 0;
            if (WinHttpReadData(hRequest, buf.data(), dwSize, &dwDownloaded)) {
                outBody.append(buf.data(), dwDownloaded);
            }
        } while (dwSize > 0);
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return bResults && !outBody.empty();
}

bool UpdateManager::fetchHttpsText(const std::string& url, std::string& outBody) {
    outBody.clear();
    std::wstring currentUrl(url.begin(), url.end());
    std::wstring curHost, curPath;
    INTERNET_PORT curPort = INTERNET_DEFAULT_HTTPS_PORT;
    if (!crackHttpsUrl(currentUrl, curHost, curPath, curPort)) return false;

    HINTERNET hSession = WinHttpOpen(L"VirtualCamNative-Updater/3.5.0 (Windows NT)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;

    HINTERNET hConnect = nullptr;
    HINTERNET hRequest = nullptr;
    DWORD statusCode = 0;

    for (int hop = 0; hop < 5; ++hop) {
        if (!crackHttpsUrl(currentUrl, curHost, curPath, curPort)) {
            WinHttpCloseHandle(hSession);
            return false;
        }
        hConnect = WinHttpConnect(hSession, curHost.c_str(), curPort, 0);
        if (!hConnect) break;
        hRequest = WinHttpOpenRequest(hConnect, L"GET", curPath.c_str(), NULL,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!hRequest) {
            WinHttpCloseHandle(hConnect);
            hConnect = nullptr;
            break;
        }
        DWORD noRedirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &noRedirect, sizeof(noRedirect));
        BOOL bOk = WinHttpSendRequest(hRequest, L"User-Agent: VirtualCamNative-Updater/3.5.0\r\n", (DWORD)-1L,
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (bOk) bOk = WinHttpReceiveResponse(hRequest, NULL);
        if (!bOk) {
            WinHttpCloseHandle(hRequest); hRequest = nullptr;
            WinHttpCloseHandle(hConnect); hConnect = nullptr;
            break;
        }
        DWORD scSize = sizeof(statusCode);
        statusCode = 0;
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize, WINHTTP_NO_HEADER_INDEX);
        if (statusCode == 301 || statusCode == 302 || statusCode == 307 || statusCode == 308) {
            wchar_t locBuf[2048] = { 0 };
            DWORD locSize = sizeof(locBuf);
            bool hasLoc = WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION,
                                              WINHTTP_HEADER_NAME_BY_INDEX, locBuf, &locSize, WINHTTP_NO_HEADER_INDEX) == TRUE;
            WinHttpCloseHandle(hRequest); hRequest = nullptr;
            WinHttpCloseHandle(hConnect); hConnect = nullptr;
            if (!hasLoc || !locBuf[0]) break;
            currentUrl = locBuf;
            continue;
        }
        break;
    }

    if (hRequest && statusCode == 200) {
        DWORD dwSize = 0;
        while (WinHttpQueryDataAvailable(hRequest, &dwSize) && dwSize > 0) {
            std::vector<char> buf((std::min)(dwSize, (DWORD)65536));
            DWORD dwRead = 0;
            if (WinHttpReadData(hRequest, buf.data(), (DWORD)buf.size(), &dwRead) && dwRead > 0) {
                outBody.append(buf.data(), dwRead);
                if (outBody.size() > 256 * 1024) break;
            } else {
                break;
            }
        }
    }
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return statusCode == 200 && !outBody.empty();
}

void UpdateManager::performDownload(const std::string& url, const std::string& expectedSha256, int64_t expectedSize, bool isZip) {
    std::wstring currentUrl(url.begin(), url.end());
    std::wstring curHost, curPath;
    INTERNET_PORT curPort = INTERNET_DEFAULT_HTTPS_PORT;
    if (!crackHttpsUrl(currentUrl, curHost, curPath, curPort)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Недоверенный или неверный HTTPS URL обновления";
        return;
    }

    std::filesystem::path stagingRoot = getUpdateStagingRoot();
    std::wstring targetFilePath;
    if (isZip) {
        targetFilePath = (stagingRoot / L"VirtualCam_Update.zip").wstring();
    } else if (url.find("Setup") != std::string::npos || url.find("setup") != std::string::npos) {
        targetFilePath = (stagingRoot / L"VirtualCam_Setup_Update.exe").wstring();
    } else {
        targetFilePath = (stagingRoot / L"VirtualCam_Update.exe").wstring();
    }

    HINTERNET hSession = WinHttpOpen(L"VirtualCamNative-Updater/3.5.0 (Windows NT)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Ошибка инициализации сетевого стека WinHTTP";
        return;
    }

    HINTERNET hConnect = nullptr;
    HINTERNET hRequest = nullptr;
    DWORD statusCode = 0;

    for (int redirectHop = 0; redirectHop < 5; ++redirectHop) {
        if (!crackHttpsUrl(currentUrl, curHost, curPath, curPort)) {
            WinHttpCloseHandle(hSession);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Заблокирован редирект на недоверенный URL";
            return;
        }

        hConnect = WinHttpConnect(hSession, curHost.c_str(), curPort, 0);
        if (!hConnect) break;

        hRequest = WinHttpOpenRequest(hConnect, L"GET", curPath.c_str(), NULL,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!hRequest) {
            WinHttpCloseHandle(hConnect);
            hConnect = nullptr;
            break;
        }

        DWORD noRedirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &noRedirect, sizeof(noRedirect));

        BOOL bOk = WinHttpSendRequest(hRequest, L"User-Agent: VirtualCamNative-Updater/3.5.0\r\nAccept: application/octet-stream\r\n", (DWORD)-1L,
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (bOk) bOk = WinHttpReceiveResponse(hRequest, NULL);
        if (!bOk) {
            WinHttpCloseHandle(hRequest); hRequest = nullptr;
            WinHttpCloseHandle(hConnect); hConnect = nullptr;
            break;
        }

        DWORD scSize = sizeof(statusCode);
        statusCode = 0;
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode == 301 || statusCode == 302 || statusCode == 307 || statusCode == 308) {
            wchar_t locBuf[2048] = { 0 };
            DWORD locSize = sizeof(locBuf);
            bool hasLoc = WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION,
                                              WINHTTP_HEADER_NAME_BY_INDEX, locBuf, &locSize, WINHTTP_NO_HEADER_INDEX) == TRUE;
            WinHttpCloseHandle(hRequest); hRequest = nullptr;
            WinHttpCloseHandle(hConnect); hConnect = nullptr;
            if (!hasLoc || !locBuf[0]) break;
            currentUrl = locBuf;
            continue;
        }
        break;
    }

    if (!hRequest || statusCode != 200) {
        if (hRequest) WinHttpCloseHandle(hRequest);
        if (hConnect) WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Сервер загрузки вернул ошибку (HTTP " + std::to_string(statusCode) + ")";
        return;
    }

    std::ofstream out(targetFilePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = isZip ? "Не удалось создать временный ZIP файл" : "Не удалось создать временный файл инсталлятора";
        return;
    }

    if (expectedSize <= 0) {
        wchar_t lenHeader[64] = { 0 };
        DWORD headerSize = sizeof(lenHeader);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                lenHeader, &headerSize, WINHTTP_NO_HEADER_INDEX)) {
            try { expectedSize = std::stoll(lenHeader); } catch (...) {}
        }
    }

    int64_t totalDownloaded = 0;
    DWORD dwSize = 0;
    std::vector<char> buffer(65536);

    while (true) {
        dwSize = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &dwSize) || dwSize == 0) {
            break;
        }

        DWORD dwRead = 0;
        DWORD toRead = (std::min)(dwSize, (DWORD)buffer.size());
        if (WinHttpReadData(hRequest, buffer.data(), toRead, &dwRead) && dwRead > 0) {
            out.write(buffer.data(), dwRead);
            totalDownloaded += dwRead;

            int progressPct = 0;
            if (expectedSize > 0) {
                progressPct = static_cast<int>((totalDownloaded * 100) / expectedSize);
                if (progressPct > 100) progressPct = 100;
            }

            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_info.downloaded_bytes = totalDownloaded;
                m_info.progress = progressPct;
            }
        } else {
            break;
        }
    }

    out.close();
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (totalDownloaded == 0 || (expectedSize > 0 && totalDownloaded < expectedSize * 0.95)) {
        DeleteFileW(targetFilePath.c_str());
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "Файл скачан не полностью";
        return;
    }

    {
        std::ifstream sigIn(targetFilePath, std::ios::binary);
        unsigned char hdr[4] = { 0 };
        sigIn.read(reinterpret_cast<char*>(hdr), 4);
        std::streamsize got = sigIn.gcount();
        bool validSig = isZip
            ? (got >= 4 && hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 0x03 && hdr[3] == 0x04)
            : (got >= 2 && hdr[0] == 'M' && hdr[1] == 'Z');
        if (!validSig) {
            sigIn.close();
            DeleteFileW(targetFilePath.c_str());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Повреждённый или поддельный файл обновления";
            return;
        }
    }

    if (expectedSha256.empty()) {
        DeleteFileW(targetFilePath.c_str());
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "error";
        m_info.error_message = "В релизе отсутствует обязательная контрольная сумма SHA-256 (обновление заблокировано)";
        return;
    }

    {
        std::string actualSha256 = computeFileSha256(targetFilePath);
        if (actualSha256.empty() || _stricmp(actualSha256.c_str(), expectedSha256.c_str()) != 0) {
            DeleteFileW(targetFilePath.c_str());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Ошибка проверки контрольной суммы SHA-256 (файл повреждён или подменён)";
            return;
        }
    }

    if (isZip) {
        std::filesystem::path stagedDir = stagingRoot / L"VirtualCam_Update";

        std::error_code ec;
        std::filesystem::remove_all(stagedDir, ec);
        std::filesystem::create_directories(stagedDir, ec);

        wchar_t sysDir[MAX_PATH];
        GetSystemDirectoryW(sysDir, MAX_PATH);
        std::wstring tarExePath = std::wstring(sysDir) + L"\\tar.exe";
        std::wstring psExePath = std::wstring(sysDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
        bool tarExists = std::filesystem::exists(tarExePath, ec);

        std::wstring appName;
        std::wstring tarCmd;
        if (tarExists) {
            appName = tarExePath;
            tarCmd = L"\"" + tarExePath + L"\" -xf \"" + targetFilePath + L"\" -C \"" + stagedDir.wstring() + L"\"";
        } else {
            appName = psExePath;
            const std::wstring psScript =
                L"Expand-Archive -LiteralPath '" + escapePowerShellSingleQuoted(targetFilePath) +
                L"' -DestinationPath '" + escapePowerShellSingleQuoted(stagedDir.wstring()) + L"' -Force";
            tarCmd = L"\"" + psExePath + L"\" -NoProfile -NonInteractive -EncodedCommand " + base64EncodeUtf16Le(psScript);
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(appName.c_str(), &tarCmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 30000);
            DWORD exitCode = 1;
            GetExitCodeProcess(pi.hProcess, &exitCode);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);

            if (!std::filesystem::exists(stagedDir / "VirtualCam.exe", ec) && !std::filesystem::exists(stagedDir / "VirtualCamNative.exe", ec)) {
                for (const auto& entry : std::filesystem::directory_iterator(stagedDir, ec)) {
                    if (entry.is_directory(ec) && (std::filesystem::exists(entry.path() / "VirtualCam.exe", ec) || std::filesystem::exists(entry.path() / "VirtualCamNative.exe", ec))) {
                        for (const auto& sub : std::filesystem::directory_iterator(entry.path(), ec)) {
                            std::error_code moveEc;
                            std::filesystem::copy(sub.path(), stagedDir / sub.path().filename(),
                                                  std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, moveEc);
                        }
                        std::filesystem::remove_all(entry.path(), ec);
                        break;
                    }
                }
            }

            if (exitCode != 0 || std::filesystem::is_empty(stagedDir, ec)) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_info.status = "error";
                m_info.error_message = "Ошибка распаковки архива обновления";
                return;
            }

            DeleteFileW(targetFilePath.c_str());
        } else {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_info.status = "error";
            m_info.error_message = "Не удалось запустить утилиту распаковки архива";
            return;
        }
    }

    char narrowBuf[MAX_PATH * 2] = { 0 };
    WideCharToMultiByte(CP_UTF8, 0, targetFilePath.c_str(), -1, narrowBuf, sizeof(narrowBuf), nullptr, nullptr);
    std::string narrowTarget(narrowBuf);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_info.status = "ready";
        m_info.progress = 100;
        m_info.downloaded_file_path = narrowTarget;
    }
}
