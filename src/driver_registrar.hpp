#pragma once

#include <windows.h>
#include <shellapi.h>
#include <filesystem>
#include <string>
#include "mf_shared_mem.hpp"

inline bool isRunAsAdmin() {
    BOOL isAdmin = FALSE;
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;

    if (AllocateAndInitializeSid(&ntAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
        DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        CheckTokenMembership(nullptr, adminGroup, &isAdmin);
        FreeSid(adminGroup);
    }
    return isAdmin == TRUE;
}

inline bool relaunchAsAdmin(const std::wstring& extraArg = L"--register", bool waitForCompletion = false) {
    wchar_t exePath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;

    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.lpVerb = L"runas";
    sei.lpFile = exePath;
    sei.lpParameters = extraArg.c_str();
    sei.nShow = SW_NORMAL;
    sei.fMask = SEE_MASK_FLAG_NO_UI | (waitForCompletion ? SEE_MASK_NOCLOSEPROCESS : 0);

    if (ShellExecuteExW(&sei) != TRUE) {
        return false;
    }
    if (waitForCompletion && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 15000);
        CloseHandle(sei.hProcess);
    }
    return true;
}

inline std::filesystem::path getExpectedVirtualCamDllPath() {
    wchar_t exePath[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return {};
    return std::filesystem::path(exePath).parent_path() / L"VirtualCam.dll";
}

inline std::filesystem::path getExpectedVirtualCam32DllPath() {
    wchar_t exePath[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return {};
    return std::filesystem::path(exePath).parent_path() / L"VirtualCam32.dll";
}

inline bool isComDllRegisteredToPath(const std::wstring& categoryInstanceSubkey, const std::wstring& clsidStr, const std::filesystem::path& expectedDllPath, REGSAM wowFlag = KEY_WOW64_64KEY) {
    HKEY hCatKey = nullptr;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, categoryInstanceSubkey.c_str(), 0, KEY_READ | wowFlag, &hCatKey) != ERROR_SUCCESS) {
        return false;
    }
    RegCloseKey(hCatKey);

    std::wstring inprocKey = L"SOFTWARE\\Classes\\CLSID\\" + clsidStr + L"\\InprocServer32";
    HKEY hInproc = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, inprocKey.c_str(), 0, KEY_READ | wowFlag, &hInproc) != ERROR_SUCCESS) {
        return false;
    }

    wchar_t registeredPath[MAX_PATH * 2] = {};
    DWORD type = 0;
    DWORD cbData = sizeof(registeredPath);
    LSTATUS st = RegQueryValueExW(hInproc, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(registeredPath), &cbData);
    RegCloseKey(hInproc);

    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || registeredPath[0] == L'\0') {
        return false;
    }

    std::error_code ec;
    std::filesystem::path regPath(registeredPath);
    if (std::filesystem::exists(regPath, ec) && std::filesystem::exists(expectedDllPath, ec)) {
        if (std::filesystem::equivalent(regPath, expectedDllPath, ec)) {
            return true;
        }
    }
    return _wcsicmp(regPath.lexically_normal().c_str(), expectedDllPath.lexically_normal().c_str()) == 0;
}

inline bool isCameraRegistered() {
    std::filesystem::path expectedDll = getExpectedVirtualCamDllPath();
    if (expectedDll.empty()) return false;
    std::wstring catSubkey = std::wstring(L"CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\") + SZ_CLSID_NativeVirtualCam;
    return isComDllRegisteredToPath(catSubkey, SZ_CLSID_NativeVirtualCam, expectedDll);
}

inline bool isWin11MfRegistered() {
    std::filesystem::path expectedDll = getExpectedVirtualCamDllPath();
    if (expectedDll.empty()) return false;
    std::wstring inprocKey = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + SZ_CLSID_Win11MFVirtualCam + L"\\InprocServer32";
    HKEY hInproc = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, inprocKey.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &hInproc) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t registeredPath[MAX_PATH * 2] = {};
    DWORD type = 0;
    DWORD cbData = sizeof(registeredPath);
    LSTATUS st = RegQueryValueExW(hInproc, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(registeredPath), &cbData);
    RegCloseKey(hInproc);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || registeredPath[0] == L'\0') {
        return false;
    }
    std::error_code ec;
    std::filesystem::path regPath(registeredPath);
    if (std::filesystem::exists(regPath, ec) && std::filesystem::exists(expectedDll, ec)) {
        if (std::filesystem::equivalent(regPath, expectedDll, ec)) {
            return true;
        }
    }
    return _wcsicmp(regPath.lexically_normal().c_str(), expectedDll.lexically_normal().c_str()) == 0;
}

inline bool isMicRegistered() {
    std::filesystem::path expectedDll = getExpectedVirtualCamDllPath();
    if (expectedDll.empty()) return false;
    std::wstring catSubkey = std::wstring(L"CLSID\\{33D9A762-90C8-11d0-BD43-00A0C911CE86}\\Instance\\") + SZ_CLSID_VirtualCamNativeMic;
    return isComDllRegisteredToPath(catSubkey, SZ_CLSID_VirtualCamNativeMic, expectedDll);
}

inline bool isCamera32Registered() {
    std::filesystem::path expectedDll = getExpectedVirtualCam32DllPath();
    std::error_code ec;
    if (expectedDll.empty() || !std::filesystem::exists(expectedDll, ec)) return true;
    std::wstring catSubkey = std::wstring(L"CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\") + SZ_CLSID_NativeVirtualCam;
    return isComDllRegisteredToPath(catSubkey, SZ_CLSID_NativeVirtualCam, expectedDll, KEY_WOW64_32KEY);
}

inline bool isMic32Registered() {
    std::filesystem::path expectedDll = getExpectedVirtualCam32DllPath();
    std::error_code ec;
    if (expectedDll.empty() || !std::filesystem::exists(expectedDll, ec)) return true;
    std::wstring catSubkey = std::wstring(L"CLSID\\{33D9A762-90C8-11d0-BD43-00A0C911CE86}\\Instance\\") + SZ_CLSID_VirtualCamNativeMic;
    return isComDllRegisteredToPath(catSubkey, SZ_CLSID_VirtualCamNativeMic, expectedDll, KEY_WOW64_32KEY);
}

inline bool registerVirtualCam32Dll() {
    std::filesystem::path dllPath = getExpectedVirtualCam32DllPath();
    std::error_code ec;
    if (dllPath.empty() || !std::filesystem::exists(dllPath, ec)) return true;

    wchar_t sysWowDir[MAX_PATH] = {};
    UINT len = GetSystemWow64DirectoryW(sysWowDir, MAX_PATH);
    std::filesystem::path regsvrPath;
    if (len > 0 && len < MAX_PATH) {
        regsvrPath = std::filesystem::path(sysWowDir) / L"regsvr32.exe";
    } else {
        wchar_t winDir[MAX_PATH] = {};
        if (GetWindowsDirectoryW(winDir, MAX_PATH) == 0) return false;
        regsvrPath = std::filesystem::path(winDir) / L"SysWOW64" / L"regsvr32.exe";
    }
    if (!std::filesystem::exists(regsvrPath, ec)) return false;

    std::wstring cmdLine = L"\"" + regsvrPath.wstring() + L"\" /s \"" + dllPath.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(regsvrPath.c_str(), cmdLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exitCode == 0;
}

inline bool registerVirtualCamDll() {
    std::filesystem::path dllPath = getExpectedVirtualCamDllPath();
    if (dllPath.empty() || !std::filesystem::exists(dllPath)) return false;

    HMODULE hDll = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!hDll) return false;

    using DllRegFn = HRESULT(STDAPICALLTYPE*)();
    auto pfnRegister = reinterpret_cast<DllRegFn>(GetProcAddress(hDll, "DllRegisterServer"));
    if (!pfnRegister) {
        FreeLibrary(hDll);
        return false;
    }

    HRESULT hr = pfnRegister();
    FreeLibrary(hDll);
    return SUCCEEDED(hr);
}

inline bool registerVirtualMicDevice(const std::wstring& dllPath) {
    HKEY hKey = nullptr;
    std::wstring clsidStr = SZ_CLSID_VirtualCamNativeMic;
    std::wstring keyPath = L"CLSID\\" + clsidStr;

    if (RegCreateKeyExW(HKEY_CLASSES_ROOT, keyPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    const wchar_t* friendlyName = L"VirtualCam Native Microphone";
    RegSetValueExW(hKey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(friendlyName), static_cast<DWORD>((wcslen(friendlyName) + 1) * sizeof(wchar_t)));

    HKEY hInproc = nullptr;
    if (RegCreateKeyExW(hKey, L"InprocServer32", 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hInproc, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(hInproc, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(dllPath.c_str()), static_cast<DWORD>((dllPath.length() + 1) * sizeof(wchar_t)));
        const wchar_t* threading = L"Both";
        RegSetValueExW(hInproc, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(threading), static_cast<DWORD>((wcslen(threading) + 1) * sizeof(wchar_t)));
        RegCloseKey(hInproc);
    }
    RegCloseKey(hKey);

    std::wstring catPath = L"CLSID\\{33D9A762-90C8-11d0-BD43-00A0C911CE86}\\Instance\\" + clsidStr;
    HKEY hCat = nullptr;
    if (RegCreateKeyExW(HKEY_CLASSES_ROOT, catPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hCat, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(hCat, L"FriendlyName", 0, REG_SZ, reinterpret_cast<const BYTE*>(friendlyName), static_cast<DWORD>((wcslen(friendlyName) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hCat, L"CLSID", 0, REG_SZ, reinterpret_cast<const BYTE*>(clsidStr.c_str()), static_cast<DWORD>((clsidStr.length() + 1) * sizeof(wchar_t)));
        RegCloseKey(hCat);
    }

    return true;
}

inline bool registerAllDrivers() {
    std::filesystem::path dllPath = getExpectedVirtualCamDllPath();
    if (dllPath.empty()) return false;

    bool ok64 = registerVirtualCamDll();
    bool ok32 = registerVirtualCam32Dll();
    return ok64 && ok32;
}
