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
    std::error_code ec;
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::filesystem::path appDir = std::filesystem::path(exePath).parent_path();
        std::filesystem::path localAdb = appDir / L"adb" / L"adb.exe";
        if (std::filesystem::exists(localAdb, ec)) return localAdb.wstring();
        localAdb = appDir / L"adb.exe";
        if (std::filesystem::exists(localAdb, ec)) return localAdb.wstring();
    }

    wchar_t localAppData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData))) {
        std::filesystem::path sdkPath = std::filesystem::path(localAppData) / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe";
        if (std::filesystem::exists(sdkPath, ec)) return sdkPath.wstring();
    }

    wchar_t profile[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH) > 0) {
        std::filesystem::path sdkPath = std::filesystem::path(profile) / L"AppData" / L"Local" / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe";
        if (std::filesystem::exists(sdkPath, ec)) return sdkPath.wstring();
    }

    wchar_t resolved[MAX_PATH] = {};
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, resolved, nullptr) > 0) {
        return std::wstring(resolved);
    }

    return L"";
}

bool sendAdbSocketCommand(const std::string& cmd, std::string* outPayload) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    DWORD timeout = 120;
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

    auto sendAll = [](SOCKET sock, const char* data, size_t len) -> bool {
        size_t sentTotal = 0;
        while (sentTotal < len) {
            int n = send(sock, data + sentTotal, static_cast<int>(len - sentTotal), 0);
            if (n <= 0) return false;
            sentTotal += static_cast<size_t>(n);
        }
        return true;
    };
    auto recvExact = [](SOCKET sock, char* dst, size_t len) -> bool {
        size_t got = 0;
        while (got < len) {
            int n = recv(sock, dst + got, static_cast<int>(len - got), 0);
            if (n <= 0) return false;
            got += static_cast<size_t>(n);
        }
        return true;
    };

    char hexLen[5];
    snprintf(hexLen, sizeof(hexLen), "%04x", static_cast<unsigned int>(cmd.length()));
    std::string packet = std::string(hexLen) + cmd;
    if (!sendAll(s, packet.c_str(), packet.length())) {
        closesocket(s);
        return false;
    }

    char reply[5] = { 0 };
    bool ok = recvExact(s, reply, 4) && memcmp(reply, "OKAY", 4) == 0;
    if (ok && outPayload) {
        char payloadHex[5] = { 0 };
        if (recvExact(s, payloadHex, 4)) {
            unsigned int pLen = 0;
            if (sscanf(payloadHex, "%04x", &pLen) == 1 && pLen > 0 && pLen <= 16384) {
                outPayload->resize(pLen);
                if (!recvExact(s, &(*outPayload)[0], pLen)) {
                    outPayload->clear();
                }
            } else {
                outPayload->clear();
            }
        }
    }
    closesocket(s);
    return ok;
}

bool hasAttachedAdbUsbDevice() {
    std::string devList;
    if (!sendAdbSocketCommand("host:devices", &devList)) {
        return false;
    }
    return devList.find("\tdevice") != std::string::npos || devList.find("device\n") != std::string::npos;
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
    std::wstring adbExe = findAdbExecutable();
    if (adbExe.empty()) {
        logDebug("[ADB] adb.exe не найден");
        return false;
    }

    auto runHiddenAdb = [&adbExe](const std::wstring& args, DWORD waitMs) {
        STARTUPINFOW s{};
        PROCESS_INFORMATION p{};
        s.cb = sizeof(s);
        s.dwFlags = STARTF_USESHOWWINDOW;
        s.wShowWindow = SW_HIDE;

        std::wstring cmdLine = L"\"" + adbExe + L"\" " + args;
        std::vector<wchar_t> vec(cmdLine.begin(), cmdLine.end());
        vec.push_back(L'\0');

        if (CreateProcessW(adbExe.c_str(), vec.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &s, &p)) {
            WaitForSingleObject(p.hProcess, waitMs);
            CloseHandle(p.hProcess);
            CloseHandle(p.hThread);
        }
    };

    runHiddenAdb(L"start-server", 800);

    ok1 = sendAdbSocketCommand("host:forward:tcp:8554;tcp:8554");
    ok2 = sendAdbSocketCommand("host:forward:tcp:8080;tcp:8080");
    sendAdbSocketCommand("host:reverse:forward:tcp:8000;tcp:8000");
    if (ok1 && ok2) {
        g_lastAdbForwardTick.store(now);
        return true;
    }

    // 3. Фоллбэк через adb.exe forward / reverse
    runHiddenAdb(L"forward tcp:8554 tcp:8554", 1000);
    runHiddenAdb(L"forward tcp:8080 tcp:8080", 1000);
    runHiddenAdb(L"reverse tcp:8000 tcp:8000", 1000);
    g_lastAdbForwardTick.store(now);
    return true;
}

void startUsbAutoConnectWorker() {
    std::thread([]() {
        setupAdbForwards();
    }).detach();
}
