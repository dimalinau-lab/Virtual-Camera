#pragma once

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/client.h>
#include <mutex>
#include <string>
#include "mf_shared_mem.hpp"
#include "debug_logger.hpp"

// Динамическая обёртка над Windows 11 MFCreateVirtualCamera (mfsensorgroup.dll)
// с безопасным фоллбэком на DirectShow для Windows 10.
class Win11VirtualCamManager {
public:
    enum VcnVirtualCamType { VcnVirtualCamType_SoftwareCameraSource = 0 };
    enum VcnVirtualCamLifetime { VcnVirtualCamLifetime_Session = 0, VcnVirtualCamLifetime_System = 1 };
    enum VcnVirtualCamAccess { VcnVirtualCamAccess_CurrentUser = 0, VcnVirtualCamAccess_AllUsers = 1 };

    struct __declspec(uuid("1C08A864-EF6C-4C75-AF59-5F2D68DA9563")) IVcnVirtualCamera : public IMFAttributes {
        virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR DeviceSourceInfo) = 0;
        virtual HRESULT STDMETHODCALLTYPE AddProperty(const void* pKey, ULONG Type, const BYTE* pbData, ULONG cbData) = 0;
        virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR EntryName, LPCWSTR SubkeyPath, DWORD dwRegType, const BYTE* pbData, ULONG cbData) = 0;
        virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback* pCallback) = 0;
        virtual HRESULT STDMETHODCALLTYPE Stop(void) = 0;
        virtual HRESULT STDMETHODCALLTYPE Remove(void) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource** ppMediaSource) = 0;
        virtual HRESULT STDMETHODCALLTYPE SendCameraProperty(REFGUID propertySet, ULONG propertyId, ULONG propertyFlags, void* propertyPayload, ULONG propertyPayloadLength, void* data, ULONG dataLength, ULONG* dataWritten) = 0;
        virtual HRESULT STDMETHODCALLTYPE CreateSyncEvent(REFGUID kseventSet, ULONG kseventId, ULONG kseventFlags, HANDLE* eventHandle, IUnknown** cameraSyncObject) = 0;
        virtual HRESULT STDMETHODCALLTYPE CreateSyncSemaphore(REFGUID kseventSet, ULONG kseventId, ULONG kseventFlags, HANDLE* semaphoreHandle, LONG semaphoreAdjustment, IUnknown** cameraSyncObject) = 0;
        virtual HRESULT STDMETHODCALLTYPE Shutdown(void) = 0;
    };

    static Win11VirtualCamManager& instance() {
        static Win11VirtualCamManager s_inst;
        return s_inst;
    }

    static bool isSupported() {
        HMODULE hMod = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hMod) return false;
        using IsSupportedFn = HRESULT (STDAPICALLTYPE*)(VcnVirtualCamType, BOOL*);
        auto fnIsSupported = reinterpret_cast<IsSupportedFn>(GetProcAddress(hMod, "MFIsVirtualCameraTypeSupported"));
        auto fnCreate = GetProcAddress(hMod, "MFCreateVirtualCamera");
        BOOL supported = FALSE;
        bool ok = (fnCreate != nullptr) &&
                  (!fnIsSupported || (SUCCEEDED(fnIsSupported(VcnVirtualCamType_SoftwareCameraSource, &supported)) && supported));
        FreeLibrary(hMod);
        return ok;
    }

    bool start(const wchar_t* friendlyName = L"VirtualCam Win11 Camera") {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_vcam) return true;

        if (!m_hMod) {
            m_hMod = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        }
        if (!m_hMod) {
            logDebug("[VCAM] mfsensorgroup.dll unavailable (Windows 10 fallback to DirectShow)");
            return false;
        }

        using IsSupportedFn = HRESULT (STDAPICALLTYPE*)(VcnVirtualCamType, BOOL*);
        using CreateVCamFn = HRESULT (STDAPICALLTYPE*)(
            VcnVirtualCamType, VcnVirtualCamLifetime, VcnVirtualCamAccess,
            LPCWSTR, LPCWSTR, const GUID*, ULONG, IVcnVirtualCamera**
        );

        auto fnIsSupported = reinterpret_cast<IsSupportedFn>(GetProcAddress(m_hMod, "MFIsVirtualCameraTypeSupported"));
        auto fnCreate = reinterpret_cast<CreateVCamFn>(GetProcAddress(m_hMod, "MFCreateVirtualCamera"));
        if (!fnCreate) {
            logDebug("[VCAM] MFCreateVirtualCamera export not found, using DirectShow filter");
            return false;
        }

        if (fnIsSupported) {
            BOOL supported = FALSE;
            if (FAILED(fnIsSupported(VcnVirtualCamType_SoftwareCameraSource, &supported)) || !supported) {
                logDebug("[VCAM] MFVirtualCameraType_SoftwareCameraSource unsupported on this OS");
                return false;
            }
        }

        Microsoft::WRL::ComPtr<IVcnVirtualCamera> vcam;
        HRESULT hr = fnCreate(
            VcnVirtualCamType_SoftwareCameraSource,
            VcnVirtualCamLifetime_Session,
            VcnVirtualCamAccess_CurrentUser,
            friendlyName,
            SZ_CLSID_Win11MFVirtualCam,
            nullptr,
            0,
            &vcam
        );
        if (FAILED(hr) || !vcam) {
            logDebug("[VCAM] MFCreateVirtualCamera failed hr=0x" + toHex(hr) + ", continuing with DirectShow");
            return false;
        }

        hr = vcam->Start(nullptr);
        if (FAILED(hr)) {
            logDebug("[VCAM] IMFVirtualCamera::Start failed hr=0x" + toHex(hr) + ", continuing with DirectShow");
            vcam->Shutdown();
            return false;
        }

        m_vcam = vcam;
        logDebug("[VCAM] Windows 11 MFCreateVirtualCamera active");
        return true;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_vcam) {
            m_vcam->Stop();
            m_vcam->Remove();
            m_vcam->Shutdown();
            m_vcam.Reset();
        }
        if (m_hMod) {
            FreeLibrary(m_hMod);
            m_hMod = nullptr;
        }
    }

    bool isActive() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_vcam != nullptr;
    }

private:
    Win11VirtualCamManager() = default;
    ~Win11VirtualCamManager() { stop(); }

    static std::string toHex(HRESULT hr) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%08lX", static_cast<unsigned long>(hr));
        return buf;
    }

    mutable std::mutex m_mutex;
    HMODULE m_hMod = nullptr;
    Microsoft::WRL::ComPtr<IVcnVirtualCamera> m_vcam;
};
