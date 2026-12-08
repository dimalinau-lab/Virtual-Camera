#pragma once
#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <cstdio>
#include <cstring>

namespace vcam_diag {

inline bool getProgramDataLogPaths(wchar_t* outDir, size_t dirCap, wchar_t* outFile, size_t fileCap, wchar_t* outBackup, size_t backupCap) {
    wchar_t base[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        len = GetTempPathW(MAX_PATH, base);
        if (len == 0 || len >= MAX_PATH) return false;
    }
    size_t blen = wcslen(base);
    while (blen > 0 && (base[blen - 1] == L'\\' || base[blen - 1] == L'/')) {
        base[--blen] = L'\0';
    }
    if (swprintf_s(outDir, dirCap, L"%s\\VirtualCamNative\\logs", base) <= 0) return false;
    if (swprintf_s(outFile, fileCap, L"%s\\vcam_driver.log", outDir) <= 0) return false;
    if (swprintf_s(outBackup, backupCap, L"%s\\vcam_driver.log.1", outDir) <= 0) return false;
    return true;
}

inline void ensureParentDirs(const wchar_t* fullDirPath) {
    wchar_t tmp[MAX_PATH] = {};
    if (wcscpy_s(tmp, fullDirPath) != 0) return;
    for (wchar_t* p = tmp; *p; ++p) {
        if ((*p == L'\\' || *p == L'/') && p != tmp && *(p - 1) != L':') {
            *p = L'\0';
            CreateDirectoryW(tmp, nullptr);
            *p = L'\\';
        }
    }
    CreateDirectoryW(tmp, nullptr);
}

inline HANDLE openAppendWithFallback(const wchar_t* primaryFile, const wchar_t* backupFile) {
    auto openFile = [](const wchar_t* path) -> HANDLE {
        return CreateFileW(
            path,
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    };

    HANDLE h = openFile(primaryFile);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 1048576LL) {
            CloseHandle(h);
            MoveFileExW(primaryFile, backupFile, MOVEFILE_REPLACE_EXISTING);
            h = openFile(primaryFile);
        }
        if (h != INVALID_HANDLE_VALUE) return h;
    }

    wchar_t tempDir[MAX_PATH] = {};
    DWORD tlen = GetTempPathW(MAX_PATH, tempDir);
    if (tlen > 0 && tlen < MAX_PATH) {
        wchar_t tempFile[MAX_PATH] = {};
        if (swprintf_s(tempFile, L"%svcam_driver.log", tempDir) > 0) {
            h = openFile(tempFile);
        }
    }
    return h;
}

inline void getCurrentProcessBaseName(char* outName, size_t cap) {
    if (!outName || cap == 0) return;
    outName[0] = '\0';
    char full[MAX_PATH] = {};
    DWORD len = GetModuleFileNameA(nullptr, full, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        strcpy_s(outName, cap, "unknown");
        return;
    }
    const char* base = strrchr(full, '\\');
    base = base ? (base + 1) : full;
    strncpy_s(outName, cap, base, _TRUNCATE);
}

} // namespace vcam_diag

inline void vcamEnsureDriverLogDir() {
    wchar_t dirPath[MAX_PATH] = {};
    wchar_t filePath[MAX_PATH] = {};
    wchar_t backupPath[MAX_PATH] = {};
    if (!vcam_diag::getProgramDataLogPaths(dirPath, MAX_PATH, filePath, MAX_PATH, backupPath, MAX_PATH)) {
        return;
    }
    vcam_diag::ensureParentDirs(dirPath);

    PSECURITY_DESCRIPTOR pSd = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)(A;OICI;0x1201BF;;;LS)(A;OICI;0x1201BF;;;AU)(A;OICI;0x1201BF;;;AC)(A;OICI;0x1201BF;;;WD)",
            SDDL_REVISION_1, &pSd, nullptr)) {
        BOOL daclPresent = FALSE, daclDefaulted = FALSE;
        PACL pDacl = nullptr;
        if (GetSecurityDescriptorDacl(pSd, &daclPresent, &pDacl, &daclDefaulted) && daclPresent && pDacl) {
            SetNamedSecurityInfoW(dirPath, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, pDacl, nullptr);
        }
        LocalFree(pSd);
    }
}

inline void vcamDriverLog(const char* tag, const char* msg) {
    if (!msg) return;
    wchar_t dirPath[MAX_PATH] = {};
    wchar_t filePath[MAX_PATH] = {};
    wchar_t backupPath[MAX_PATH] = {};
    if (!vcam_diag::getProgramDataLogPaths(dirPath, MAX_PATH, filePath, MAX_PATH, backupPath, MAX_PATH)) {
        return;
    }
    vcam_diag::ensureParentDirs(dirPath);

    HANDLE hFile = vcam_diag::openAppendWithFallback(filePath, backupPath);
    if (hFile == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    const DWORD pid = GetCurrentProcessId();
    DWORD sessId = 0;
    ProcessIdToSessionId(pid, &sessId);
    char procName[64] = {};
    vcam_diag::getCurrentProcessBaseName(procName, sizeof(procName));

    char line[768] = {};
    int len = _snprintf_s(
        line, sizeof(line), _TRUNCATE,
        "[%02u:%02u:%02u.%03u pid=%lu sess=%lu %s] [%s] %s\r\n",
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond),
        static_cast<unsigned>(st.wMilliseconds),
        static_cast<unsigned long>(pid),
        static_cast<unsigned long>(sessId),
        procName,
        tag ? tag : "DRV",
        msg);

    if (len > 0) {
        DWORD written = 0;
        WriteFile(hFile, line, static_cast<DWORD>(len), &written, nullptr);
    }
    CloseHandle(hFile);
}

inline void vcamDriverLogHr(const char* tag, const char* op, HRESULT hr) {
    char buf[256] = {};
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%s hr=0x%08lX", op ? op : "op", static_cast<unsigned long>(hr));
    vcamDriverLog(tag, buf);
}
