#include <windows.h>
#include <dshow.h>
#include <strsafe.h>
#include <sddl.h>
#include <aclapi.h>
#include "virtual_camera.hpp"
#include "dshow_cam.hpp"
#include "virtual_audio.hpp"
#include "mf_shared_mem.hpp"
#include "vcam_driver_log.hpp"
#include "version.hpp"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "strmiids.lib")

#ifdef _WIN64
#pragma comment(linker, "/EXPORT:DllGetClassObject,PRIVATE")
#pragma comment(linker, "/EXPORT:DllCanUnloadNow,PRIVATE")
#pragma comment(linker, "/EXPORT:DllRegisterServer,PRIVATE")
#pragma comment(linker, "/EXPORT:DllUnregisterServer,PRIVATE")
#pragma comment(linker, "/EXPORT:GetVirtualCamDriverVersion,PRIVATE")
#else
#pragma comment(linker, "/EXPORT:DllGetClassObject=_DllGetClassObject@12,PRIVATE")
#pragma comment(linker, "/EXPORT:DllCanUnloadNow=_DllCanUnloadNow@0,PRIVATE")
#pragma comment(linker, "/EXPORT:DllRegisterServer=_DllRegisterServer@0,PRIVATE")
#pragma comment(linker, "/EXPORT:DllUnregisterServer=_DllUnregisterServer@0,PRIVATE")
#pragma comment(linker, "/EXPORT:GetVirtualCamDriverVersion=_GetVirtualCamDriverVersion@0,PRIVATE")
#endif

extern "C" const char* __stdcall GetVirtualCamDriverVersion() {
    return VIRTUALCAM_VERSION;
}

HMODULE g_hModule = nullptr;


// Фабрика классов для видеокамеры
class VirtualCamClassFactory : public IClassFactory {
public:
    VirtualCamClassFactory() { g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~VirtualCamClassFactory() { g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_refCount);
        if (ref == 0) delete this;
        return ref;
    }

    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;

        if (riid == __uuidof(IMFActivate)) {
            auto act = Microsoft::WRL::Make<VirtualCamMFActivate>();
            if (!act) return E_OUTOFMEMORY;
            HRESULT hr = act->Initialize();
            if (FAILED(hr)) return hr;
            return act->QueryInterface(riid, ppv);
        }

        if (riid == __uuidof(IMFMediaSource) || riid == __uuidof(IMFMediaSourceEx)) {
            auto source = Microsoft::WRL::Make<VirtualCamMediaSource>();
            if (!source) return E_OUTOFMEMORY;
            HRESULT hr = source->Initialize();
            if (FAILED(hr)) return hr;
            return source->QueryInterface(riid, ppv);
        }

        DShowCaptureFilter* pFilter = new (std::nothrow) DShowCaptureFilter();
        if (!pFilter) return E_OUTOFMEMORY;

        HRESULT hr = pFilter->QueryInterface(riid, ppv);
        pFilter->Release();
        return hr;
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    long m_refCount = 1;
};

// Фабрика классов для Windows 11 Media Foundation камеры
class VirtualCamMFClassFactory : public IClassFactory {
public:
    VirtualCamMFClassFactory() { g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~VirtualCamMFClassFactory() { g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_refCount);
        if (ref == 0) delete this;
        return ref;
    }

    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;

        if (riid == __uuidof(IMFMediaSource) || riid == __uuidof(IMFMediaSourceEx)) {
            auto source = Microsoft::WRL::Make<VirtualCamMediaSource>();
            if (!source) return E_OUTOFMEMORY;
            HRESULT hr = source->Initialize();
            if (FAILED(hr)) return hr;
            return source->QueryInterface(riid, ppv);
        }

        auto act = Microsoft::WRL::Make<VirtualCamMFActivate>();
        if (!act) return E_OUTOFMEMORY;
        HRESULT hr = act->Initialize();
        if (FAILED(hr)) return hr;
        return act->QueryInterface(riid, ppv);
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    long m_refCount = 1;
};

// Фабрика классов для виртуального микрофона
class VirtualMicClassFactory : public IClassFactory {
public:
    VirtualMicClassFactory() { g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~VirtualMicClassFactory() { g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_refCount);
        if (ref == 0) delete this;
        return ref;
    }

    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;

        VirtualAudioCaptureFilter* pMicFilter = new (std::nothrow) VirtualAudioCaptureFilter();
        if (!pMicFilter) return E_OUTOFMEMORY;

        HRESULT hr = pMicFilter->QueryInterface(riid, ppv);
        pMicFilter->Release();
        return hr;
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    long m_refCount = 1;
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    if (IsEqualCLSID(rclsid, CLSID_NativeVirtualCam)) {
        auto factory = new (std::nothrow) VirtualCamClassFactory();
        if (!factory) return E_OUTOFMEMORY;
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    }

    if (IsEqualCLSID(rclsid, CLSID_Win11MFVirtualCam)) {
        auto factory = new (std::nothrow) VirtualCamMFClassFactory();
        if (!factory) return E_OUTOFMEMORY;
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    }

    if (IsEqualCLSID(rclsid, CLSID_VirtualCamNativeMic)) {
        auto factory = new (std::nothrow) VirtualMicClassFactory();
        if (!factory) return E_OUTOFMEMORY;
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    }

    return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllCanUnloadNow(void) {
    return (g_vcamComRefCount.load(std::memory_order_acquire) <= 0) ? S_OK : S_FALSE;
}

STDAPI DllUnregisterServer(void) {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool didCoInit = (hrCo == S_OK || hrCo == S_FALSE);

    IFilterMapper2* pFM2 = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, (void**)&pFM2))) {
        pFM2->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr, CLSID_NativeVirtualCam);
        pFM2->UnregisterFilter(&CLSID_AudioInputDeviceCategory, nullptr, CLSID_VirtualCamNativeMic);
        pFM2->Release();
    }

    // Зачистка реестра для видеокамеры
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\{E1D3B890-5F16-47D8-9C9D-9F0A3E8B81B1}");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\Native High-Speed Cam");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\{E1D3B890-5F16-47D8-9C9D-9F0A3E8B81B1}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\Native High-Speed Cam");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{E1D3B890-5F16-47D8-9C9D-9F0A3E8B81B1}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{E1D3B890-5F16-47D8-9C9D-9F0A3E8B81B1}");
#ifdef _WIN64
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{B4C9E2A1-7D3F-4E8A-9C1B-5F2A8D6E4C31}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{B4C9E2A1-7D3F-4E8A-9C1B-5F2A8D6E4C31}");
#endif

    // Зачистка реестра для микрофона
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{33D9A762-90C8-11D0-BD43-00A0C911CE86}\\Instance\\{A1B2C3D4-E5F6-7890-ABCD-EF0123456789}");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{33D9A762-90C8-11D0-BD43-00A0C911CE86}\\Instance\\VirtualCam Native Microphone");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{33D9A762-90C8-11D0-BD43-00A0C911CE86}\\Instance\\{A1B2C3D4-E5F6-7890-ABCD-EF0123456789}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{33D9A762-90C8-11D0-BD43-00A0C911CE86}\\Instance\\VirtualCam Native Microphone");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{A1B2C3D4-E5F6-7890-ABCD-EF0123456789}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{A1B2C3D4-E5F6-7890-ABCD-EF0123456789}");

    if (didCoInit) CoUninitialize();
    return S_OK;
}

STDAPI DllRegisterServer(void) {
    wchar_t szModule[MAX_PATH];
    if (!GetModuleFileNameW(g_hModule, szModule, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());

    DllUnregisterServer();

#ifdef _WIN64
    constexpr REGSAM kRegViewFlag = KEY_WOW64_64KEY;
#else
    constexpr REGSAM kRegViewFlag = KEY_WOW64_32KEY;
#endif

    auto regInproc = [&](HKEY root, const wchar_t* subkey, const wchar_t* friendlyName) -> LSTATUS {
        HKEY hKey = nullptr;
        LSTATUS st = RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE | kRegViewFlag, nullptr, &hKey, nullptr);
        if (st != ERROR_SUCCESS) return st;

        st = RegSetValueExW(hKey, nullptr, 0, REG_SZ, (const BYTE*)friendlyName, (DWORD)((wcslen(friendlyName) + 1) * sizeof(wchar_t)));
        if (st == ERROR_SUCCESS) {
            HKEY hInproc = nullptr;
            st = RegCreateKeyExW(hKey, L"InprocServer32", 0, nullptr, 0, KEY_WRITE | kRegViewFlag, nullptr, &hInproc, nullptr);
            if (st == ERROR_SUCCESS) {
                st = RegSetValueExW(hInproc, nullptr, 0, REG_SZ, (const BYTE*)szModule, (DWORD)((wcslen(szModule) + 1) * sizeof(wchar_t)));
                if (st == ERROR_SUCCESS) {
                    const wchar_t* threading = L"Both";
                    st = RegSetValueExW(hInproc, L"ThreadingModel", 0, REG_SZ, (const BYTE*)threading, (DWORD)((wcslen(threading) + 1) * sizeof(wchar_t)));
                }
                RegCloseKey(hInproc);
            }
        }
        RegCloseKey(hKey);
        return st;
    };

    // 1. Регистрация видеокамеры
    const wchar_t* camClsidStr = L"{E1D3B890-5F16-47D8-9C9D-9F0A3E8B81B1}";
    const wchar_t* camFriendlyName = L"Native High-Speed Cam";

    wchar_t camKeyHKLM[256];
    StringCchPrintfW(camKeyHKLM, 256, L"SOFTWARE\\Classes\\CLSID\\%s", camClsidStr);
    LSTATUS stCam = regInproc(HKEY_LOCAL_MACHINE, camKeyHKLM, camFriendlyName);
    if (stCam != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(stCam);
    }

    wchar_t camKeyHKCR[256];
    StringCchPrintfW(camKeyHKCR, 256, L"CLSID\\%s", camClsidStr);
    regInproc(HKEY_CLASSES_ROOT, camKeyHKCR, camFriendlyName);

#ifdef _WIN64
    // 1.0b. Регистрация Win11 Media Foundation COM-источника (без добавления в DirectShow-категорию, только x64)
    const wchar_t* mfClsidStr = SZ_CLSID_Win11MFVirtualCam;
    const wchar_t* mfFriendlyName = L"VirtualCam Win11 Camera";

    wchar_t mfKeyHKLM[256];
    StringCchPrintfW(mfKeyHKLM, 256, L"SOFTWARE\\Classes\\CLSID\\%s", mfClsidStr);
    LSTATUS stMf = regInproc(HKEY_LOCAL_MACHINE, mfKeyHKLM, mfFriendlyName);
    if (stMf != ERROR_SUCCESS) {
        vcamDriverLogHr("REG", "Failed to register Win11 MF CLSID", HRESULT_FROM_WIN32(stMf));
        return HRESULT_FROM_WIN32(stMf);
    }

    wchar_t mfKeyHKCR[256];
    StringCchPrintfW(mfKeyHKCR, 256, L"CLSID\\%s", mfClsidStr);
    regInproc(HKEY_CLASSES_ROOT, mfKeyHKCR, mfFriendlyName);
#endif

    // 1.1. Регистрация виртуального микрофона
    const wchar_t* micClsidStr = L"{A1B2C3D4-E5F6-7890-ABCD-EF0123456789}";
    const wchar_t* micFriendlyName = L"VirtualCam Native Microphone";
    wchar_t micKeyHKLM[256];
    StringCchPrintfW(micKeyHKLM, 256, L"SOFTWARE\\Classes\\CLSID\\%s", micClsidStr);
    LSTATUS stMic = regInproc(HKEY_LOCAL_MACHINE, micKeyHKLM, micFriendlyName);
    if (stMic != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(stMic);
    }
    wchar_t micKeyHKCR[256];
    StringCchPrintfW(micKeyHKCR, 256, L"CLSID\\%s", micClsidStr);
    regInproc(HKEY_CLASSES_ROOT, micKeyHKCR, micFriendlyName);

    // 2. Официальная регистрация видео и аудио фильтров через IFilterMapper2
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool didCoInit = (hrCo == S_OK || hrCo == S_FALSE);
    IFilterMapper2* pFM2 = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, (void**)&pFM2);
    if (SUCCEEDED(hr)) {
        // Регистрация видеофильтра
        REGPINTYPES camPinTypes{};
        camPinTypes.clsMajorType = &MEDIATYPE_Video;
        camPinTypes.clsMinorType = &MEDIASUBTYPE_NULL;

        REGFILTERPINS2 camPinReg{};
        camPinReg.dwFlags = REG_PINFLAG_B_OUTPUT;
        camPinReg.cInstances = 1;
        camPinReg.nMediaTypes = 1;
        camPinReg.lpMediaType = &camPinTypes;
        camPinReg.clsPinCategory = &PIN_CATEGORY_CAPTURE;

        REGFILTER2 camRf2{};
        camRf2.dwVersion = 2;
        camRf2.dwMerit = MERIT_DO_NOT_USE + 0x400000;
        camRf2.cPins2 = 1;
        camRf2.rgPins2 = &camPinReg;

        HRESULT hrCamReg = pFM2->RegisterFilter(
            CLSID_NativeVirtualCam,
            camFriendlyName,
            nullptr,
            &CLSID_VideoInputDeviceCategory,
            nullptr,
            &camRf2
        );

        // Регистрация аудиофильтра (микрофона)
        REGPINTYPES micPinTypes{};
        micPinTypes.clsMajorType = &MEDIATYPE_Audio;
        micPinTypes.clsMinorType = &MEDIASUBTYPE_PCM;

        REGFILTERPINS2 micPinReg{};
        micPinReg.dwFlags = REG_PINFLAG_B_OUTPUT;
        micPinReg.cInstances = 1;
        micPinReg.nMediaTypes = 1;
        micPinReg.lpMediaType = &micPinTypes;
        micPinReg.clsPinCategory = &PIN_CATEGORY_CAPTURE;

        REGFILTER2 micRf2{};
        micRf2.dwVersion = 2;
        micRf2.dwMerit = MERIT_DO_NOT_USE;
        micRf2.cPins2 = 1;
        micRf2.rgPins2 = &micPinReg;

        HRESULT hrMicReg = pFM2->RegisterFilter(
            CLSID_VirtualCamNativeMic,
            micFriendlyName,
            nullptr,
            &CLSID_AudioInputDeviceCategory,
            nullptr,
            &micRf2
        );

        if (FAILED(hrCamReg)) hr = hrCamReg;
        else if (FAILED(hrMicReg)) hr = hrMicReg;

        pFM2->Release();
    }
    if (didCoInit) CoUninitialize();

    // Подготавливаем каталог диагностических логов и права на чтение DLL для FrameServer (LocalService) и AppContainer
    vcamEnsureDriverLogDir();
    {
        PSID pSidLS = nullptr;
        PSID pSidAC = nullptr;
        ConvertStringSidToSidW(L"S-1-5-19", &pSidLS);
        ConvertStringSidToSidW(L"S-1-15-2-1", &pSidAC);

        PACL pOldDacl = nullptr;
        PSECURITY_DESCRIPTOR pSd = nullptr;
        if (GetNamedSecurityInfoW(szModule, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &pOldDacl, nullptr, &pSd) == ERROR_SUCCESS) {
            EXPLICIT_ACCESSW eas[2]{};
            ULONG count = 0;
            if (pSidLS) {
                eas[count].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
                eas[count].grfAccessMode = GRANT_ACCESS;
                eas[count].grfInheritance = NO_INHERITANCE;
                eas[count].Trustee.TrusteeForm = TRUSTEE_IS_SID;
                eas[count].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
                eas[count].Trustee.ptstrName = static_cast<LPWSTR>(pSidLS);
                count++;
            }
            if (pSidAC) {
                eas[count].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
                eas[count].grfAccessMode = GRANT_ACCESS;
                eas[count].grfInheritance = NO_INHERITANCE;
                eas[count].Trustee.TrusteeForm = TRUSTEE_IS_SID;
                eas[count].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
                eas[count].Trustee.ptstrName = static_cast<LPWSTR>(pSidAC);
                count++;
            }
            if (count > 0) {
                PACL pNewDacl = nullptr;
                if (SetEntriesInAclW(count, eas, pOldDacl, &pNewDacl) == ERROR_SUCCESS && pNewDacl) {
                    SetNamedSecurityInfoW(szModule, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, pNewDacl, nullptr);
                    LocalFree(pNewDacl);
                }
            }
            if (pSd) LocalFree(pSd);
        }
        if (pSidLS) LocalFree(pSidLS);
        if (pSidAC) LocalFree(pSidAC);
    }

    vcamDriverLogHr("REG", "DllRegisterServer completed", hr);
    return hr;
}