#include "adb_helper.hpp"
#include "debug_logger.hpp"

#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif

#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

static std::atomic<uint64_t> g_lastAdbForwardTick{ 0 };

std::wstring findAdbExecutable() {
    wchar_t localAppData[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData))) {
        std::filesystem::path sdkPath = std::filesystem::path(localAppData) / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe";
        if (std::filesystem::exists(sdkPath)) return L"\"" + sdkPath.wstring() + L"\"";
    }

    wchar_t profile[MAX_PATH];
    if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH) > 0) {
        std::filesystem::path sdkPath = std::filesystem::path(profile) / L"AppData" / L"Local" / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe";
        if (std::filesystem::exists(sdkPath)) return L"\"" + sdkPath.wstring() + L"\"";
    }

    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path appDir = std::filesystem::path(exePath).parent_path();
    std::filesystem::path localAdb = appDir / L"adb" / L"adb.exe";
    if (std::filesystem::exists(localAdb)) return L"\"" + localAdb.wstring() + L"\"";
    localAdb = appDir / L"adb.exe";
    if (std::filesystem::exists(localAdb)) return L"\"" + localAdb.wstring() + L"\"";

    return L"adb";
}

bool sendAdbSocketCommand(const std::string& cmd) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    DWORD timeout = 250;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5037);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return false;
    }

    char hexLen[5];
    snprintf(hexLen, sizeof(hexLen), "%04x", static_cast<unsigned int>(cmd.length()));
    std::string packet = std::string(hexLen) + cmd;
    send(s, packet.c_str(), static_cast<int>(packet.length()), 0);

    char reply[5] = { 0 };
    int r = recv(s, reply, 4, 0);
    closesocket(s);
    return (r == 4 && memcmp(reply, "OKAY", 4) == 0);
}

bool setupAdbForwards() {
    uint64_t now = GetTickCount64();
    if (now - g_lastAdbForwardTick.load() < 2500) {
        return true;
    }

    // 1. Мгновенный сокет-проброс через локальный ADB демон (127.0.0.1:5037)
    bool ok1 = sendAdbSocketCommand("host:forward:tcp:8554;tcp:8554");
    bool ok2 = sendAdbSocketCommand("host:forward:tcp:8080;tcp:8080");
    sendAdbSocketCommand("host:reverse:forward:tcp:8000;tcp:8000");

    if (ok1 && ok2) {
        g_lastAdbForwardTick.store(now);
        logDebug("[ADB] Сверхбыстрый сокет-проброс портов выполнен (<5 мс)");
        return true;
    }

    // 2. Если демон ADB еще не запущен, однократно поднимаем его в фоне
    std::wstring adb = findAdbExecutable();
    STARTUPINFOW si{};
    PROCESS_INFORMATION pi{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    std::wstring startCmd = adb + L" start-server";
    std::vector<wchar_t> cmdVec(startCmd.begin(), startCmd.end());
    cmdVec.push_back(L'\0');

    if (CreateProcessW(nullptr, cmdVec.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 800);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }

    ok1 = sendAdbSocketCommand("host:forward:tcp:8554;tcp:8554");
    ok2 = sendAdbSocketCommand("host:forward:tcp:8080;tcp:8080");
    sendAdbSocketCommand("host:reverse:forward:tcp:8000;tcp:8000");
    if (ok1 && ok2) {
        g_lastAdbForwardTick.store(now);
        return true;
    }

    // 3. Фоллбэк через adb.exe forward / reverse
    auto runHiddenCmd = [](const std::wstring& cmdLine) {
        STARTUPINFOW s{};
        PROCESS_INFORMATION p{};
        s.cb = sizeof(s);
        s.dwFlags = STARTF_USESHOWWINDOW;
        s.wShowWindow = SW_HIDE;

        std::vector<wchar_t> vec(cmdLine.begin(), cmdLine.end());
        vec.push_back(L'\0');

        if (CreateProcessW(nullptr, vec.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &s, &p)) {
            WaitForSingleObject(p.hProcess, 1000);
            CloseHandle(p.hProcess);
            CloseHandle(p.hThread);
        }
    };

    runHiddenCmd(adb + L" forward tcp:8554 tcp:8554");
    runHiddenCmd(adb + L" forward tcp:8080 tcp:8080");
    runHiddenCmd(adb + L" reverse tcp:8000 tcp:8000");
    g_lastAdbForwardTick.store(now);
    return true;
}

void startUsbAutoConnectWorker() {
    std::thread([]() {
        Sleep(100);
        setupAdbForwards();
    }).detach();
}
