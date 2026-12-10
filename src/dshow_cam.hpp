#pragma once
#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <strsafe.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <algorithm>
#include <chrono>
#include <vector>

#include <ks.h>
#include <ksproxy.h>
#include <ksmedia.h>

#include "mf_shared_mem.hpp"
#include "vcam_idle_card.hpp"
#include "vcam_pixel_ops.hpp"
#include "vcam_driver_log.hpp"

// Standard DirectShow I420 subtype GUID: {30323449-0000-0010-8000-00AA00389B71}
inline constexpr GUID MEDIASUBTYPE_I420_VCAM =
{ 0x30323449, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

class DShowPin;

class DShowCaptureFilter : public IBaseFilter, public IAMFilterMiscFlags {
public:
    DShowCaptureFilter();
    virtual ~DShowCaptureFilter();

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG ref = InterlockedDecrement(&m_refCount);
        if (ref == 0) delete this;
        return ref;
    }

    STDMETHODIMP GetClassID(CLSID* pClassID) override {
        if (!pClassID) return E_POINTER;
        *pClassID = CLSID_NativeVirtualCam;
        return S_OK;
    }

    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override;
    STDMETHODIMP Run(REFERENCE_TIME tStart) override;
    STDMETHODIMP GetState(DWORD dwMilliSecsTimeout, FILTER_STATE* State) override {
        (void)dwMilliSecsTimeout;
        if (!State) return E_POINTER;
        *State = m_state;
        return (m_state == State_Paused) ? VFW_S_CANT_CUE : S_OK;
    }
    FILTER_STATE GetFilterState() const { return m_state; }
    STDMETHODIMP SetSyncSource(IReferenceClock* pClock) override {
        if (m_pClock) m_pClock->Release();
        m_pClock = pClock;
        if (m_pClock) m_pClock->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** ppClock) override {
        if (!ppClock) return E_POINTER;
        *ppClock = m_pClock;
        if (m_pClock) m_pClock->AddRef();
        return S_OK;
    }

    STDMETHODIMP EnumPins(IEnumPins** ppEnum) override;
    STDMETHODIMP FindPin(LPCWSTR Id, IPin** ppPin) override;
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo) override {
        if (!pInfo) return E_POINTER;
        pInfo->pGraph = m_pGraph;
        if (m_pGraph) m_pGraph->AddRef();
        StringCchCopyW(pInfo->achName, 128, L"Native High-Speed Cam");
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) override {
        m_pGraph = pGraph;
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo) override { return E_NOTIMPL; }

    STDMETHODIMP_(ULONG) GetMiscFlags(void) override {
        return AM_FILTER_MISC_FLAGS_IS_SOURCE;
    }

private:
    long m_refCount = 1;
    FILTER_STATE m_state = State_Stopped;
    IFilterGraph* m_pGraph = nullptr;
    IReferenceClock* m_pClock = nullptr;
    DShowPin* m_pPin = nullptr;

    friend class DShowPin;
};

class DShowPin : public IPin, public IAMStreamConfig, public IQualityControl, public IKsPropertySet {
public:
    DShowPin(DShowCaptureFilter* pFilter);
    virtual ~DShowPin();

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override {
        return m_pFilter ? m_pFilter->AddRef() : 1;
    }
    STDMETHODIMP_(ULONG) Release() override {
        return m_pFilter ? m_pFilter->Release() : 0;
    }

    STDMETHODIMP Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP Disconnect() override;
    STDMETHODIMP ConnectedTo(IPin** pPin) override {
        if (!pPin) return E_POINTER;
        if (!m_pConnectedPin) return VFW_E_NOT_CONNECTED;
        *pPin = m_pConnectedPin;
        m_pConnectedPin->AddRef();
        return S_OK;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP QueryPinInfo(PIN_INFO* pInfo) override {
        if (!pInfo) return E_POINTER;
        pInfo->pFilter = static_cast<IBaseFilter*>(m_pFilter);
        if (pInfo->pFilter) pInfo->pFilter->AddRef();
        pInfo->dir = PINDIR_OUTPUT;
        StringCchCopyW(pInfo->achName, MAX_PIN_NAME, L"Capture");
        return S_OK;
    }
    STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir) override {
        if (!pPinDir) return E_POINTER;
        *pPinDir = PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR* Id) override {
        if (!Id) return E_POINTER;
        *Id = (LPWSTR)CoTaskMemAlloc(sizeof(L"Capture"));
        if (!*Id) return E_OUTOFMEMORY;
        StringCchCopyW(*Id, 8, L"Capture");
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** ppEnum) override;
    STDMETHODIMP QueryInternalConnections(IPin** apPin, ULONG* nPin) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override { return S_OK; }
    STDMETHODIMP EndFlush() override { return S_OK; }
    STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate) override { return S_OK; }

    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** ppmt) override;
    STDMETHODIMP GetNumberOfCapabilities(int* piCount, int* piSize) override;
    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC) override;

    STDMETHODIMP Notify(IBaseFilter* pSelf, Quality q) override { return S_OK; }
    STDMETHODIMP SetSink(IQualityControl* piqc) override { return S_OK; }

    STDMETHODIMP Set(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData, DWORD cbInstanceData, LPVOID pPropData, DWORD cbPropData) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP Get(REFGUID guidPropSet, DWORD dwPropID, LPVOID pInstanceData, DWORD cbInstanceData, LPVOID pPropData, DWORD cbPropData, DWORD* pcbReturned) override {
        if (guidPropSet == AMPROPSETID_Pin && dwPropID == AMPROPERTY_PIN_CATEGORY) {
            if (!pPropData || cbPropData < sizeof(GUID)) return E_POINTER;
            *reinterpret_cast<GUID*>(pPropData) = PIN_CATEGORY_CAPTURE;
            if (pcbReturned) *pcbReturned = sizeof(GUID);
            return S_OK;
        }
        return E_PROP_ID_UNSUPPORTED;
    }
    STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD* pTypeSupport) override {
        if (guidPropSet == AMPROPSETID_Pin && dwPropID == AMPROPERTY_PIN_CATEGORY) {
            if (pTypeSupport) *pTypeSupport = KSPROPERTY_SUPPORT_GET;
            return S_OK;
        }
        return E_PROP_ID_UNSUPPORTED;
    }

    void StartStreaming();
    void StopStreaming();
    void FillMediaType(AM_MEDIA_TYPE* pmt, int capIndex, int maxWidthOverride = -1);
    void FillMediaTypeSpec(AM_MEDIA_TYPE* pmt, int width, int height, REFERENCE_TIME avgTimePerFrame, int subtypeIndex);

    struct CapSpec {
        int width;
        int height;
        REFERENCE_TIME avgTimePerFrame;
        int subtypeIndex; // 0 = I420, 1 = NV12, 2 = YUY2, 3 = RGB24, 4 = RGB32
    };

    static constexpr CapSpec kCapabilities[] = {
        { 3840, 2160, 333333, 0 }, // I420 4K30 (Chromium/WebRTC when 4K selected)
        { 1920, 1080, 333333, 0 }, // I420 1080p30
        { 1280,  720, 333333, 0 }, // I420 720p30
        {  960,  540, 333333, 0 }, // I420 540p30
        {  640,  360, 333333, 0 }, // I420 360p30
        { 3840, 2160, 333333, 1 }, // NV12 4K30 (OBS / native NV12)
        { 1920, 1080, 333333, 1 }, // NV12 1080p30
        { 1280,  720, 333333, 1 }, // NV12 720p30
        {  960,  540, 333333, 1 }, // NV12 540p30
        {  640,  360, 333333, 1 }, // NV12 360p30
        { 3840, 2160, 333333, 2 }, // YUY2 4K30
        { 1920, 1080, 333333, 2 }, // YUY2 1080p30
        { 1280,  720, 333333, 2 }, // YUY2 720p30
        {  960,  540, 333333, 2 }, // YUY2 540p30
        {  640,  360, 333333, 2 }, // YUY2 360p30
        { 1920, 1080, 333333, 3 }, // RGB24 1080p30 (Legacy fallback)
        { 1280,  720, 333333, 3 }, // RGB24 720p30
        {  640,  360, 333333, 3 }, // RGB24 360p30
        { 1920, 1080, 333333, 4 }, // RGB32 1080p30
        { 1280,  720, 333333, 4 }, // RGB32 720p30
        {  640,  360, 333333, 4 }, // RGB32 360p30
    };
    static constexpr int kNumCapabilities = static_cast<int>(sizeof(kCapabilities) / sizeof(kCapabilities[0]));
    static constexpr int kNumMediaTypes = kNumCapabilities;
    static constexpr int kNumSubtypes = 5;

    void SetCapabilityCeilingForTest(int maxWidth) { m_testMaxWidth = maxWidth; }
    void SetSharedMemNamesForTest(const char* shmName, const char* evtName) {
        m_shmName = (shmName && *shmName) ? shmName : MF_VCAM_MEM_NAME;
        m_evtName = (evtName && *evtName) ? evtName : MF_VCAM_EVENT_NAME;
    }

    int GetActiveMaxWidth() const {
        if (m_testMaxWidth > 0) return m_testMaxWidth;
        if (m_pSharedBuffer) {
            const auto* hdr = reinterpret_cast<const MFVirtualCamHeader*>(m_pSharedBuffer);
            const uint32_t longEdge = (std::max)(hdr->width, hdr->height);
            if (hdr->magic == 0x4D465643 && longEdge >= 640 && longEdge <= 3840) {
                return static_cast<int>(longEdge);
            }
        }
        HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, m_shmName);
        if (hMap) {
            const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(MFVirtualCamHeader));
            int foundWidth = 0;
            if (view) {
                const auto* hdr = reinterpret_cast<const MFVirtualCamHeader*>(view);
                const uint32_t longEdge = (std::max)(hdr->width, hdr->height);
                if (hdr->magic == 0x4D465643 && longEdge >= 640 && longEdge <= 3840) {
                    foundWidth = static_cast<int>(longEdge);
                }
                UnmapViewOfFile(view);
            }
            CloseHandle(hMap);
            if (foundWidth > 0) return foundWidth;
        }
        return 1920;
    }

    int GetActiveCapCountForMaxWidth(int maxW) const {
        int count = 0;
        for (int i = 0; i < kNumCapabilities; ++i) {
            if (kCapabilities[i].width <= maxW) ++count;
        }
        return count > 0 ? count : 1;
    }

    const CapSpec* GetActiveCapForMaxWidth(int activeIndex, int maxW) const {
        if (activeIndex < 0) return nullptr;
        int seen = 0;
        for (int i = 0; i < kNumCapabilities; ++i) {
            if (kCapabilities[i].width <= maxW) {
                if (seen == activeIndex) return &kCapabilities[i];
                ++seen;
            }
        }
        return nullptr;
    }

    int GetActiveCapCount() const {
        return GetActiveCapCountForMaxWidth(GetActiveMaxWidth());
    }

    const CapSpec* GetActiveCap(int activeIndex) const {
        return GetActiveCapForMaxWidth(activeIndex, GetActiveMaxWidth());
    }

    static int SubtypeToIndex(const GUID& subtype) {
        if (subtype == MEDIASUBTYPE_I420_VCAM) return 0;
        if (subtype == MEDIASUBTYPE_NV12) return 1;
        if (subtype == MEDIASUBTYPE_YUY2) return 2;
        if (subtype == MEDIASUBTYPE_RGB24) return 3;
        if (subtype == MEDIASUBTYPE_RGB32) return 4;
        return 0;
    }

    static size_t BytesPerFrame(const GUID& subtype, int w, int h) {
        if (subtype == MEDIASUBTYPE_RGB32) return static_cast<size_t>(w) * h * 4;
        if (subtype == MEDIASUBTYPE_RGB24) return static_cast<size_t>(w) * h * 3;
        if (subtype == MEDIASUBTYPE_YUY2)  return static_cast<size_t>(w) * h * 2;
        return static_cast<size_t>(w) * h * 3 / 2;
    }

    static bool ExtractVideoDimensions(const AM_MEDIA_TYPE* pmt, int& w, int& h, REFERENCE_TIME& avgTime) {
        if (!pmt || !pmt->pbFormat) return false;
        if (pmt->formattype == FORMAT_VideoInfo && pmt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
            const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(pmt->pbFormat);
            w = vih->bmiHeader.biWidth;
            h = abs(vih->bmiHeader.biHeight);
            avgTime = vih->AvgTimePerFrame;
            return true;
        }
        if (pmt->formattype == FORMAT_VideoInfo2 && pmt->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
            const auto* vih2 = reinterpret_cast<const VIDEOINFOHEADER2*>(pmt->pbFormat);
            w = vih2->bmiHeader.biWidth;
            h = abs(vih2->bmiHeader.biHeight);
            avgTime = vih2->AvgTimePerFrame;
            return true;
        }
        return false;
    }

private:
    void StreamingLoop();

    std::mutex m_pinMutex;
    DShowCaptureFilter* m_pFilter = nullptr;
    IPin* m_pConnectedPin = nullptr;
    IMemInputPin* m_pInputPin = nullptr;
    IMemAllocator* m_pAllocator = nullptr;

    std::atomic<bool> m_isStreaming{ false };
    std::thread m_streamThread;

    HANDLE m_hSharedMem = nullptr;
    uint8_t* m_pSharedBuffer = nullptr;
    bool m_isWritableView = false;
    bool m_countedReader = false;
    HANDLE m_hFrameEvent = nullptr;

    int m_width = 1280;
    int m_height = 720;
    int m_testMaxWidth = 0;
    const char* m_shmName = MF_VCAM_MEM_NAME;
    const char* m_evtName = MF_VCAM_EVENT_NAME;
    bool m_formatExplicitlySet = false;
    GUID m_selectedSubtype = MEDIASUBTYPE_I420_VCAM;
    REFERENCE_TIME m_avgTimePerFrame = 333333;
    LONGLONG m_frameCounter = 0;
};

class DShowEnumPins : public IEnumPins {
public:
    DShowEnumPins(DShowPin* pPin) : m_pPin(pPin) {
        if (m_pPin) m_pPin->AddRef();
    }
    ~DShowEnumPins() {
        if (m_pPin) m_pPin->Release();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumPins) {
            *ppv = static_cast<IEnumPins*>(this);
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

    STDMETHODIMP Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched) override {
        if (!ppPins) return E_POINTER;
        if (cPins == 0) {
            if (pcFetched) *pcFetched = 0;
            return S_OK;
        }

        ULONG fetched = 0;
        if (m_index == 0 && cPins > 0 && m_pPin) {
            ppPins[0] = static_cast<IPin*>(m_pPin);
            m_pPin->AddRef();
            m_index = 1;
            fetched = 1;
        }

        if (pcFetched) {
            *pcFetched = fetched;
        }
        return (fetched == cPins) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Skip(ULONG cPins) override {
        m_index += cPins;
        return (m_index >= 1) ? S_FALSE : S_OK;
    }

    STDMETHODIMP Reset() override {
        m_index = 0;
        return S_OK;
    }

    STDMETHODIMP Clone(IEnumPins** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        auto* pClone = new (std::nothrow) DShowEnumPins(m_pPin);
        if (!pClone) {
            *ppEnum = nullptr;
            return E_OUTOFMEMORY;
        }
        pClone->m_index = m_index;
        *ppEnum = pClone;
        return S_OK;
    }

private:
    long m_refCount = 1;
    DShowPin* m_pPin = nullptr;
    ULONG m_index = 0;
};

class DShowEnumMediaTypes : public IEnumMediaTypes {
public:
    DShowEnumMediaTypes(DShowPin* pPin, int maxWidthOverride = -1) : m_pPin(pPin) {
        g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
        if (m_pPin) {
            m_pPin->AddRef();
            m_maxWidth = (maxWidthOverride > 0) ? maxWidthOverride : m_pPin->GetActiveMaxWidth();
        }
    }
    ~DShowEnumMediaTypes() {
        if (m_pPin) m_pPin->Release();
        g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes) {
            *ppv = static_cast<IEnumMediaTypes*>(this);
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

    STDMETHODIMP Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes, ULONG* pcFetched) override;

    STDMETHODIMP Skip(ULONG cMediaTypes) override {
        m_index += cMediaTypes;
        const ULONG capCount = m_pPin ? static_cast<ULONG>(m_pPin->GetActiveCapCountForMaxWidth(m_maxWidth)) : 0;
        return (m_index >= capCount) ? S_FALSE : S_OK;
    }

    STDMETHODIMP Reset() override {
        m_index = 0;
        return S_OK;
    }

    STDMETHODIMP Clone(IEnumMediaTypes** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        auto* pClone = new (std::nothrow) DShowEnumMediaTypes(m_pPin, m_maxWidth);
        if (!pClone) {
            *ppEnum = nullptr;
            return E_OUTOFMEMORY;
        }
        pClone->m_index = m_index;
        *ppEnum = pClone;
        return S_OK;
    }

private:
    long m_refCount = 1;
    DShowPin* m_pPin = nullptr;
    ULONG m_index = 0;
    int m_maxWidth = 1920;
};

inline STDMETHODIMP DShowCaptureFilter::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    if (riid == IID_IUnknown || riid == IID_IBaseFilter || riid == IID_IMediaFilter) {
        *ppv = static_cast<IBaseFilter*>(this);
    }
    else if (riid == IID_IPersist) {
        *ppv = static_cast<IPersist*>(this);
    }
    else if (riid == IID_IAMFilterMiscFlags) {
        *ppv = static_cast<IAMFilterMiscFlags*>(this);
    }
    else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

inline DShowCaptureFilter::DShowCaptureFilter() {
    g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
    m_pPin = new DShowPin(this);
}

inline DShowCaptureFilter::~DShowCaptureFilter() {
    Stop();
    if (m_pPin) {
        m_pPin->Disconnect();
        delete m_pPin;
        m_pPin = nullptr;
    }
    if (m_pClock) {
        m_pClock->Release();
        m_pClock = nullptr;
    }
    g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
}

inline STDMETHODIMP DShowCaptureFilter::EnumPins(IEnumPins** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = nullptr;

    if (!m_pPin) return E_UNEXPECTED;

    DShowEnumPins* pEnum = new (std::nothrow) DShowEnumPins(m_pPin);
    if (!pEnum) return E_OUTOFMEMORY;

    *ppEnum = pEnum;
    return S_OK;
}

inline STDMETHODIMP DShowCaptureFilter::FindPin(LPCWSTR Id, IPin** ppPin) {
    if (!ppPin) return E_POINTER;
    *ppPin = nullptr;

    if (!m_pPin) return VFW_E_NOT_FOUND;

    if (Id == nullptr ||
        _wcsicmp(Id, L"Capture") == 0 ||
        _wcsicmp(Id, L"~capture") == 0 ||
        wcscmp(Id, L"0") == 0 ||
        wcscmp(Id, L"1") == 0)
    {
        *ppPin = m_pPin;
        m_pPin->AddRef();
        return S_OK;
    }
    return VFW_E_NOT_FOUND;
}

inline STDMETHODIMP DShowCaptureFilter::Stop() {
    m_state = State_Stopped;
    if (m_pPin) m_pPin->StopStreaming();
    return S_OK;
}

inline STDMETHODIMP DShowCaptureFilter::Pause() {
    m_state = State_Paused;
    // Live capture filter must not push samples while paused; otherwise downstream Receive() can block Stop().
    if (m_pPin) m_pPin->StopStreaming();
    return S_OK;
}

inline STDMETHODIMP DShowCaptureFilter::Run(REFERENCE_TIME tStart) {
    m_state = State_Running;
    if (m_pPin) m_pPin->StartStreaming();
    return S_OK;
}

inline DShowPin::DShowPin(DShowCaptureFilter* pFilter) : m_pFilter(pFilter) {}

inline DShowPin::~DShowPin() {
    Disconnect();
}

inline STDMETHODIMP DShowPin::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    if (riid == IID_IUnknown || riid == IID_IPin) {
        *ppv = static_cast<IPin*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IAMStreamConfig) {
        *ppv = static_cast<IAMStreamConfig*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IQualityControl) {
        *ppv = static_cast<IQualityControl*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IKsPropertySet) {
        *ppv = static_cast<IKsPropertySet*>(this);
        AddRef();
        return S_OK;
    }

    return E_NOINTERFACE;
}

inline void DShowPin::FillMediaTypeSpec(AM_MEDIA_TYPE* pmt, int width, int height, REFERENCE_TIME avgTimePerFrame, int subtypeIndex) {
    ZeroMemory(pmt, sizeof(AM_MEDIA_TYPE));
    pmt->majortype = MEDIATYPE_Video;
    pmt->bFixedSizeSamples = TRUE;
    pmt->bTemporalCompression = FALSE;
    pmt->formattype = FORMAT_VideoInfo;
    pmt->cbFormat = sizeof(VIDEOINFOHEADER);
    pmt->pUnk = nullptr;

    VIDEOINFOHEADER* vih = (VIDEOINFOHEADER*)CoTaskMemAlloc(sizeof(VIDEOINFOHEADER));
    if (!vih) return;
    ZeroMemory(vih, sizeof(VIDEOINFOHEADER));
    vih->rcSource = RECT{ 0, 0, width, height };
    vih->rcTarget = RECT{ 0, 0, width, height };
    vih->AvgTimePerFrame = (avgTimePerFrame > 0) ? avgTimePerFrame : 333333LL;
    vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    vih->bmiHeader.biWidth = width;
    vih->bmiHeader.biPlanes = 1;

    if (subtypeIndex == 0) {
        pmt->subtype = MEDIASUBTYPE_I420_VCAM;
        pmt->lSampleSize = (ULONG)(width * height * 3 / 2);
        vih->bmiHeader.biHeight = height;
        vih->bmiHeader.biBitCount = 12;
        vih->bmiHeader.biCompression = MAKEFOURCC('I', '4', '2', '0');
        vih->bmiHeader.biSizeImage = pmt->lSampleSize;
    }
    else if (subtypeIndex == 1) {
        pmt->subtype = MEDIASUBTYPE_NV12;
        pmt->lSampleSize = (ULONG)(width * height * 3 / 2);
        vih->bmiHeader.biHeight = height;
        vih->bmiHeader.biBitCount = 12;
        vih->bmiHeader.biCompression = MAKEFOURCC('N', 'V', '1', '2');
        vih->bmiHeader.biSizeImage = pmt->lSampleSize;
    }
    else if (subtypeIndex == 2) {
        pmt->subtype = MEDIASUBTYPE_YUY2;
        pmt->lSampleSize = (ULONG)(width * height * 2);
        vih->bmiHeader.biHeight = height;
        vih->bmiHeader.biBitCount = 16;
        vih->bmiHeader.biCompression = MAKEFOURCC('Y', 'U', 'Y', '2');
        vih->bmiHeader.biSizeImage = pmt->lSampleSize;
    }
    else if (subtypeIndex == 3) {
        pmt->subtype = MEDIASUBTYPE_RGB24;
        pmt->lSampleSize = (ULONG)(width * height * 3);
        vih->bmiHeader.biHeight = height;
        vih->bmiHeader.biBitCount = 24;
        vih->bmiHeader.biCompression = BI_RGB;
        vih->bmiHeader.biSizeImage = pmt->lSampleSize;
    }
    else {
        pmt->subtype = MEDIASUBTYPE_RGB32;
        pmt->lSampleSize = (ULONG)(width * height * 4);
        vih->bmiHeader.biHeight = height;
        vih->bmiHeader.biBitCount = 32;
        vih->bmiHeader.biCompression = BI_RGB;
        vih->bmiHeader.biSizeImage = pmt->lSampleSize;
    }
    vih->dwBitRate = static_cast<DWORD>((static_cast<uint64_t>(pmt->lSampleSize) * 8ULL * 10000000ULL) / static_cast<uint64_t>(vih->AvgTimePerFrame));
    pmt->pbFormat = (BYTE*)vih;
}

inline void DShowPin::FillMediaType(AM_MEDIA_TYPE* pmt, int capIndex, int maxWidthOverride) {
    const int maxW = (maxWidthOverride > 0) ? maxWidthOverride : GetActiveMaxWidth();
    const CapSpec* cap = GetActiveCapForMaxWidth(capIndex, maxW);
    if (!cap) cap = GetActiveCapForMaxWidth(0, maxW);
    if (!cap) cap = &kCapabilities[0];
    FillMediaTypeSpec(pmt, cap->width, cap->height, cap->avgTimePerFrame, cap->subtypeIndex);
}

inline STDMETHODIMP DShowPin::Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) {
    if (!pReceivePin) return E_POINTER;
    if (m_pConnectedPin) {
        vcamDriverLog("DSHOW", "Connect failed: already connected");
        return VFW_E_ALREADY_CONNECTED;
    }

    AM_MEDIA_TYPE mt{};
    bool allocated = false;
    HRESULT hr = E_FAIL;

    auto trySubtypeLoop = [&](int w, int h, REFERENCE_TIME avgTime, int preferredIdx) -> HRESULT {
        AM_MEDIA_TYPE candidate{};
        FillMediaTypeSpec(&candidate, w, h, avgTime, preferredIdx);
        HRESULT res = pReceivePin->ReceiveConnection(this, &candidate);
        for (int idx = 0; FAILED(res) && idx < kNumSubtypes; ++idx) {
            if (idx == preferredIdx) continue;
            if (candidate.pbFormat) {
                CoTaskMemFree(candidate.pbFormat);
                candidate.pbFormat = nullptr;
            }
            FillMediaTypeSpec(&candidate, w, h, avgTime, idx);
            res = pReceivePin->ReceiveConnection(this, &candidate);
        }
        if (SUCCEEDED(res)) {
            mt = candidate;
            allocated = true;
        } else if (candidate.pbFormat) {
            CoTaskMemFree(candidate.pbFormat);
        }
        return res;
    };

    if (pmt) {
        if (pmt->majortype != GUID_NULL && pmt->majortype != MEDIATYPE_Video) {
            vcamDriverLog("DSHOW", "Connect rejected: non-video majortype");
            return VFW_E_TYPE_NOT_ACCEPTED;
        }

        if (pmt->subtype == GUID_NULL || pmt->formattype == GUID_NULL) {
            int reqW = m_width;
            int reqH = m_height;
            REFERENCE_TIME reqTime = m_avgTimePerFrame;
            if (!m_formatExplicitlySet) {
                if (const CapSpec* cap0 = GetActiveCap(0)) {
                    reqW = cap0->width;
                    reqH = cap0->height;
                }
            }
            int extW = 0, extH = 0;
            REFERENCE_TIME extTime = 0;
            if (ExtractVideoDimensions(pmt, extW, extH, extTime) &&
                extW >= 2 && extH >= 2 && (extW & 1) == 0 && (extH & 1) == 0 && extW <= 3840 && extH <= 2160) {
                reqW = extW;
                reqH = extH;
                if (extTime > 0) reqTime = extTime;
            }
            m_width = reqW;
            m_height = reqH;
            m_avgTimePerFrame = reqTime;
            m_formatExplicitlySet = true;
            hr = trySubtypeLoop(m_width, m_height, m_avgTimePerFrame, SubtypeToIndex(m_selectedSubtype));
        } else {
            if (QueryAccept(pmt) != S_OK) {
                vcamDriverLog("DSHOW", "Connect rejected: QueryAccept returned S_FALSE");
                return VFW_E_TYPE_NOT_ACCEPTED;
            }
            mt = *pmt;
            int extW = 0, extH = 0;
            REFERENCE_TIME extTime = 0;
            if (ExtractVideoDimensions(pmt, extW, extH, extTime) && extW > 0 && extH > 0) {
                m_width = extW;
                m_height = extH;
                m_formatExplicitlySet = true;
                if (extTime > 0) m_avgTimePerFrame = extTime;
            }
            hr = pReceivePin->ReceiveConnection(this, &mt);
        }
    }
    else {
        if (!m_formatExplicitlySet) {
            if (const CapSpec* cap0 = GetActiveCap(0)) {
                m_width = cap0->width;
                m_height = cap0->height;
            }
        }
        hr = trySubtypeLoop(m_width, m_height, m_avgTimePerFrame, SubtypeToIndex(m_selectedSubtype));
    }

    if (SUCCEEDED(hr)) {
        m_pConnectedPin = pReceivePin;
        m_pConnectedPin->AddRef();
        m_selectedSubtype = mt.subtype;

        hr = m_pConnectedPin->QueryInterface(IID_IMemInputPin, (void**)&m_pInputPin);
        if (SUCCEEDED(hr)) {
            ALLOCATOR_PROPERTIES prop{}, actual{};
            prop.cBuffers = 2;
            prop.cbBuffer = static_cast<long>(BytesPerFrame(m_selectedSubtype, m_width, m_height));
            prop.cbAlign = 1;
            prop.cbPrefix = 0;

            hr = m_pInputPin->GetAllocator(&m_pAllocator);
            if (SUCCEEDED(hr) && m_pAllocator) {
                hr = m_pAllocator->SetProperties(&prop, &actual);
                if (FAILED(hr) || actual.cbBuffer < prop.cbBuffer) {
                    m_pAllocator->Release();
                    m_pAllocator = nullptr;
                    hr = E_FAIL;
                }
            }
            if (FAILED(hr) || !m_pAllocator) {
                hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, (void**)&m_pAllocator);
                if (SUCCEEDED(hr) && m_pAllocator) {
                    actual = {};
                    hr = m_pAllocator->SetProperties(&prop, &actual);
                    if (SUCCEEDED(hr) && actual.cbBuffer < prop.cbBuffer) {
                        hr = E_FAIL;
                    }
                }
            }
            if (SUCCEEDED(hr) && m_pAllocator) {
                hr = m_pInputPin->NotifyAllocator(m_pAllocator, FALSE);
            }
        }
        if (FAILED(hr)) {
            vcamDriverLogHr("DSHOW", "Connect allocator setup failed", hr);
            if (m_pAllocator) { m_pAllocator->Release(); m_pAllocator = nullptr; }
            if (m_pInputPin) { m_pInputPin->Release(); m_pInputPin = nullptr; }
            if (m_pConnectedPin) { m_pConnectedPin->Release(); m_pConnectedPin = nullptr; }
        } else {
            char msg[128] = {};
            _snprintf_s(msg, sizeof(msg), _TRUNCATE, "Connected %dx%d subtypeIdx=%d", m_width, m_height, SubtypeToIndex(m_selectedSubtype));
            vcamDriverLog("DSHOW", msg);
        }
    } else {
        vcamDriverLogHr("DSHOW", "ReceiveConnection failed", hr);
    }

    if (allocated && mt.pbFormat) {
        CoTaskMemFree(mt.pbFormat);
    }
    return hr;
}

inline STDMETHODIMP DShowPin::ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt) {
    (void)pConnector;
    (void)pmt;
    return VFW_E_INVALID_DIRECTION;
}

inline STDMETHODIMP DShowPin::Disconnect() {
    StopStreaming();
    std::lock_guard<std::mutex> lock(m_pinMutex);
    if (m_pAllocator) {
        m_pAllocator->Decommit();
        m_pAllocator->Release();
        m_pAllocator = nullptr;
    }
    if (m_pInputPin) {
        m_pInputPin->Release();
        m_pInputPin = nullptr;
    }
    if (m_pConnectedPin) {
        m_pConnectedPin->Release();
        m_pConnectedPin = nullptr;
    }
    return S_OK;
}

inline STDMETHODIMP DShowPin::ConnectionMediaType(AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_POINTER;
    FillMediaTypeSpec(pmt, m_width, m_height, m_avgTimePerFrame, SubtypeToIndex(m_selectedSubtype));
    return S_OK;
}

inline STDMETHODIMP DShowPin::QueryAccept(const AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_POINTER;
    if (pmt->majortype != MEDIATYPE_Video) return S_FALSE;

    if (pmt->subtype != MEDIASUBTYPE_I420_VCAM &&
        pmt->subtype != MEDIASUBTYPE_NV12 &&
        pmt->subtype != MEDIASUBTYPE_YUY2 &&
        pmt->subtype != MEDIASUBTYPE_RGB24 &&
        pmt->subtype != MEDIASUBTYPE_RGB32) {
        return S_FALSE;
    }

    if (pmt->formattype == FORMAT_VideoInfo || pmt->formattype == FORMAT_VideoInfo2) {
        int w = 0, h = 0;
        REFERENCE_TIME avgTime = 0;
        if (!ExtractVideoDimensions(pmt, w, h, avgTime)) return S_FALSE;
        if (w < 2 || h < 2 || (w & 1) || (h & 1) || w > 3840 || h > 2160) {
            return S_FALSE;
        }
    }
    return S_OK;
}

inline STDMETHODIMP DShowPin::EnumMediaTypes(IEnumMediaTypes** ppEnum) {
    if (!ppEnum) return E_POINTER;
    *ppEnum = new (std::nothrow) DShowEnumMediaTypes(this);
    return *ppEnum ? S_OK : E_OUTOFMEMORY;
}

inline STDMETHODIMP DShowEnumMediaTypes::Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes, ULONG* pcFetched) {
    if (!ppMediaTypes) return E_POINTER;
    if (cMediaTypes == 0) {
        if (pcFetched) *pcFetched = 0;
        return S_OK;
    }

    ULONG count = 0;
    const ULONG capCount = static_cast<ULONG>(m_pPin->GetActiveCapCountForMaxWidth(m_maxWidth));
    while (m_index < capCount && count < cMediaTypes) {
        AM_MEDIA_TYPE* pmt = (AM_MEDIA_TYPE*)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
        if (!pmt) break;
        m_pPin->FillMediaType(pmt, m_index, m_maxWidth);
        ppMediaTypes[count++] = pmt;
        m_index++;
    }

    if (pcFetched) *pcFetched = count;
    return (count == cMediaTypes) ? S_OK : S_FALSE;
}

inline STDMETHODIMP DShowPin::SetFormat(AM_MEDIA_TYPE* pmt) {
    if (!pmt) return E_POINTER;
    if (QueryAccept(pmt) != S_OK) return VFW_E_TYPE_NOT_ACCEPTED;

    std::lock_guard<std::mutex> lock(m_pinMutex);
    if (m_isStreaming.load() || (m_pFilter && m_pFilter->GetFilterState() != State_Stopped)) {
        return VFW_E_WRONG_STATE;
    }

    if (pmt->formattype == FORMAT_VideoInfo || pmt->formattype == FORMAT_VideoInfo2) {
        int w = 0, h = 0;
        REFERENCE_TIME avgTime = 0;
        if (!ExtractVideoDimensions(pmt, w, h, avgTime) || w <= 0 || h <= 0) return E_INVALIDARG;
        m_width = w;
        m_height = h;
        m_formatExplicitlySet = true;
        if (avgTime > 0) {
            m_avgTimePerFrame = avgTime;
        }
    }
    m_selectedSubtype = pmt->subtype;

    if (m_pConnectedPin && m_pAllocator && m_pInputPin) {
        ALLOCATOR_PROPERTIES curProps{};
        const long neededBytes = static_cast<long>(BytesPerFrame(m_selectedSubtype, m_width, m_height));
        if (FAILED(m_pAllocator->GetProperties(&curProps)) || curProps.cbBuffer < neededBytes) {
            m_pAllocator->Decommit();
            ALLOCATOR_PROPERTIES req{}, actual{};
            req.cBuffers = (curProps.cBuffers >= 2) ? curProps.cBuffers : 2;
            req.cbBuffer = neededBytes;
            req.cbAlign = 1;
            req.cbPrefix = 0;
            HRESULT hrAlloc = m_pAllocator->SetProperties(&req, &actual);
            if (FAILED(hrAlloc) || actual.cbBuffer < neededBytes) {
                IMemAllocator* fallbackAlloc = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, (void**)&fallbackAlloc)) && fallbackAlloc) {
                    actual = {};
                    if (SUCCEEDED(fallbackAlloc->SetProperties(&req, &actual)) && actual.cbBuffer >= neededBytes) {
                        m_pAllocator->Release();
                        m_pAllocator = fallbackAlloc;
                    } else {
                        fallbackAlloc->Release();
                    }
                }
            }
            m_pInputPin->NotifyAllocator(m_pAllocator, FALSE);
        }
    }
    return S_OK;
}

inline STDMETHODIMP DShowPin::GetFormat(AM_MEDIA_TYPE** ppmt) {
    if (!ppmt) return E_POINTER;
    int outW = m_width;
    int outH = m_height;
    if (!m_pConnectedPin && !m_formatExplicitlySet) {
        if (const CapSpec* cap0 = GetActiveCap(0)) {
            outW = cap0->width;
            outH = cap0->height;
        }
    }
    AM_MEDIA_TYPE* pmt = (AM_MEDIA_TYPE*)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
    if (!pmt) return E_OUTOFMEMORY;
    FillMediaTypeSpec(pmt, outW, outH, m_avgTimePerFrame, SubtypeToIndex(m_selectedSubtype));
    if (!pmt->pbFormat) { CoTaskMemFree(pmt); return E_OUTOFMEMORY; }
    *ppmt = pmt;
    return S_OK;
}

inline STDMETHODIMP DShowPin::GetNumberOfCapabilities(int* piCount, int* piSize) {
    if (!piCount || !piSize) return E_POINTER;
    *piCount = GetActiveCapCount();
    *piSize = sizeof(VIDEO_STREAM_CONFIG_CAPS);
    return S_OK;
}

inline STDMETHODIMP DShowPin::GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC) {
    if (!ppmt || !pSCC) return E_POINTER;
    const CapSpec* cap = GetActiveCap(iIndex);
    if (!cap) return S_FALSE;

    AM_MEDIA_TYPE* pmt = (AM_MEDIA_TYPE*)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
    if (!pmt) return E_OUTOFMEMORY;
    FillMediaTypeSpec(pmt, cap->width, cap->height, cap->avgTimePerFrame, cap->subtypeIndex);
    if (!pmt->pbFormat) { CoTaskMemFree(pmt); return E_OUTOFMEMORY; }
    *ppmt = pmt;

    VIDEO_STREAM_CONFIG_CAPS* caps = (VIDEO_STREAM_CONFIG_CAPS*)pSCC;
    ZeroMemory(caps, sizeof(VIDEO_STREAM_CONFIG_CAPS));
    caps->guid = FORMAT_VideoInfo;
    caps->VideoStandard = 0;
    caps->InputSize.cx = cap->width;
    caps->InputSize.cy = cap->height;
    caps->MinCroppingSize.cx = cap->width;
    caps->MinCroppingSize.cy = cap->height;
    caps->MaxCroppingSize.cx = cap->width;
    caps->MaxCroppingSize.cy = cap->height;
    caps->CropGranularityX = 1;
    caps->CropGranularityY = 1;
    caps->CropAlignX = 0;
    caps->CropAlignY = 0;
    caps->MinOutputSize.cx = cap->width;
    caps->MinOutputSize.cy = cap->height;
    caps->MaxOutputSize.cx = cap->width;
    caps->MaxOutputSize.cy = cap->height;
    caps->OutputGranularityX = 1;
    caps->OutputGranularityY = 1;
    caps->MinFrameInterval = 166666;
    caps->MaxFrameInterval = 666666;

    return S_OK;
}

inline void DShowPin::StartStreaming() {
    std::lock_guard<std::mutex> lock(m_pinMutex);
    if (m_isStreaming.load() || m_streamThread.joinable()) return;
    m_isStreaming = true;
    m_frameCounter = 0;
    m_isWritableView = false;
    m_countedReader = false;

    m_hSharedMem = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, m_shmName);
    if (m_hSharedMem) {
        m_pSharedBuffer = (uint8_t*)MapViewOfFile(m_hSharedMem, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (m_pSharedBuffer) {
            m_isWritableView = true;
        } else {
            CloseHandle(m_hSharedMem);
            m_hSharedMem = nullptr;
        }
    }
    if (!m_pSharedBuffer) {
        m_hSharedMem = OpenFileMappingA(FILE_MAP_READ, FALSE, m_shmName);
        if (m_hSharedMem) {
            m_pSharedBuffer = (uint8_t*)MapViewOfFile(m_hSharedMem, FILE_MAP_READ, 0, 0, 0);
            m_isWritableView = false;
        }
    }
    if (m_pSharedBuffer && m_isWritableView) {
        auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&hdr->activeReaders));
        m_countedReader = true;
    }
    m_hFrameEvent = OpenEventA(SYNCHRONIZE, FALSE, m_evtName);

    if (m_pAllocator) {
        m_pAllocator->Commit();
    }

    m_streamThread = std::thread(&DShowPin::StreamingLoop, this);
}

inline void DShowPin::StopStreaming() {
    std::thread threadToJoin;
    IPin* connectedPinToFlush = nullptr;
    IMemAllocator* allocatorToDecommit = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_pinMutex);
        m_isStreaming = false;
        if (m_streamThread.joinable()) {
            threadToJoin = std::move(m_streamThread);
        }
        connectedPinToFlush = m_pConnectedPin;
        if (connectedPinToFlush) {
            connectedPinToFlush->AddRef();
        }
        allocatorToDecommit = m_pAllocator;
        if (allocatorToDecommit) {
            allocatorToDecommit->AddRef();
        }
    }
    // Flush downstream and decommit before join so a blocked Receive()/GetBuffer() unblocks immediately.
    if (connectedPinToFlush) {
        connectedPinToFlush->BeginFlush();
    }
    if (allocatorToDecommit) {
        allocatorToDecommit->Decommit();
        allocatorToDecommit->Release();
    }
    if (threadToJoin.joinable()) {
        threadToJoin.join();
    }
    if (connectedPinToFlush) {
        connectedPinToFlush->EndFlush();
        connectedPinToFlush->Release();
    }
    std::lock_guard<std::mutex> lock(m_pinMutex);
    if (m_pSharedBuffer) {
        if (m_isWritableView && m_countedReader) {
            auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
            for (;;) {
                LONG cur = static_cast<LONG>(hdr->activeReaders);
                if (cur <= 0) break;
                if (InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&hdr->activeReaders), cur - 1, cur) == cur) {
                    break;
                }
            }
        }
        UnmapViewOfFile(m_pSharedBuffer);
        m_pSharedBuffer = nullptr;
    }
    m_isWritableView = false;
    m_countedReader = false;
    if (m_hSharedMem) {
        CloseHandle(m_hSharedMem);
        m_hSharedMem = nullptr;
    }
    if (m_hFrameEvent) {
        CloseHandle(m_hFrameEvent);
        m_hFrameEvent = nullptr;
    }
}

inline void DShowPin::StreamingLoop() {
    const size_t nv12Size = (size_t)m_width * m_height * 3 / 2;
    const size_t yuy2Size = (size_t)m_width * m_height * 2;
    const size_t rgbSize = (size_t)m_width * m_height * 3;
    const size_t rgb32Size = (size_t)m_width * m_height * 4;
    std::vector<uint8_t> localNv12Scratch(nv12Size);
    std::vector<uint8_t> localSrcScratch;
    auto nextFrameTick = std::chrono::steady_clock::now();
    const auto frameInterval = std::chrono::microseconds((m_avgTimePerFrame > 0) ? (m_avgTimePerFrame / 10) : 33333);
    uint64_t lastReopenAttemptMs = 0;

    auto closeStaleShm = [&]() {
        if (m_pSharedBuffer) {
            if (m_isWritableView && m_countedReader) {
                auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
                for (;;) {
                    LONG cur = static_cast<LONG>(hdr->activeReaders);
                    if (cur <= 0) break;
                    if (InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&hdr->activeReaders), cur - 1, cur) == cur) {
                        break;
                    }
                }
            }
            UnmapViewOfFile(m_pSharedBuffer);
            m_pSharedBuffer = nullptr;
        }
        m_isWritableView = false;
        m_countedReader = false;
        if (m_hSharedMem) {
            CloseHandle(m_hSharedMem);
            m_hSharedMem = nullptr;
        }
        if (m_hFrameEvent) {
            CloseHandle(m_hFrameEvent);
            m_hFrameEvent = nullptr;
        }
    };

    while (m_isStreaming) {
        const uint64_t nowCheckMs = GetTickCount64();
        if (m_pSharedBuffer) {
            const auto* hdr = reinterpret_cast<const MFVirtualCamHeader*>(m_pSharedBuffer);
            const bool stale = (hdr->writerTick == 0 || (nowCheckMs - hdr->writerTick) > 3000);
            if (stale && (nowCheckMs - lastReopenAttemptMs) >= 500) {
                lastReopenAttemptMs = nowCheckMs;
                closeStaleShm();
            }
        }

        if (!m_pSharedBuffer) {
            m_hSharedMem = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, m_shmName);
            if (m_hSharedMem) {
                m_pSharedBuffer = (uint8_t*)MapViewOfFile(m_hSharedMem, FILE_MAP_ALL_ACCESS, 0, 0, 0);
                if (m_pSharedBuffer) {
                    m_isWritableView = true;
                } else {
                    CloseHandle(m_hSharedMem);
                    m_hSharedMem = nullptr;
                }
            }
            if (!m_pSharedBuffer) {
                m_hSharedMem = OpenFileMappingA(FILE_MAP_READ, FALSE, m_shmName);
                if (m_hSharedMem) {
                    m_pSharedBuffer = (uint8_t*)MapViewOfFile(m_hSharedMem, FILE_MAP_READ, 0, 0, 0);
                    m_isWritableView = false;
                }
            }
            if (m_pSharedBuffer && m_isWritableView && !m_countedReader) {
                auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(&hdr->activeReaders));
                m_countedReader = true;
            }
        }
        if (!m_hFrameEvent) {
            m_hFrameEvent = OpenEventA(SYNCHRONIZE, FALSE, m_evtName);
        }

        if (m_hFrameEvent) {
            DWORD waitMs = static_cast<DWORD>((frameInterval.count() + 999) / 1000);
            if (waitMs < 8) waitMs = 8;
            WaitForSingleObject(m_hFrameEvent, waitMs);
            auto nowTick = std::chrono::steady_clock::now();
            if (nowTick < nextFrameTick) {
                std::this_thread::sleep_until(nextFrameTick);
            }
            nextFrameTick = (std::max)(nowTick, nextFrameTick) + frameInterval;
        } else {
            std::this_thread::sleep_for(frameInterval);
        }

        if (!m_isStreaming) break;

        if (m_pInputPin && m_pAllocator) {
            IMediaSample* pSample = nullptr;
            HRESULT hr = m_pAllocator->GetBuffer(&pSample, nullptr, nullptr, 0);

            if (hr == VFW_E_NOT_COMMITTED) {
                m_pAllocator->Commit();
                hr = m_pAllocator->GetBuffer(&pSample, nullptr, nullptr, 0);
            }

            if (SUCCEEDED(hr) && pSample) {
                bool stopLoop = false;
                BYTE* pDst = nullptr;
                const size_t requiredBytes = BytesPerFrame(m_selectedSubtype, m_width, m_height);
                const long sampleCapacity = pSample->GetSize();
                if (sampleCapacity > 0 && static_cast<size_t>(sampleCapacity) >= requiredBytes &&
                    SUCCEEDED(pSample->GetPointer(&pDst)) && pDst) {
                    bool frameCopied = false;
                    if (m_pSharedBuffer) {
                        const auto* hdr = reinterpret_cast<const MFVirtualCamHeader*>(m_pSharedBuffer);
                        uint64_t nowMs = GetTickCount64();
                        bool isAlive = (hdr->writerTick != 0 && (nowMs - hdr->writerTick) <= 3000);
                        if (isAlive && hdr->magic == 0x4D465643) {
                            const uint8_t* pSrc = m_pSharedBuffer + sizeof(MFVirtualCamHeader);
                            uint8_t* copyTarget = (m_selectedSubtype == MEDIASUBTYPE_NV12) ? pDst : localNv12Scratch.data();
                            uint32_t copiedW = 0, copiedH = 0;
                            bool copiedScaled = false;

                            for (int attempt = 0; attempt < 4; ++attempt) {
                                int32_t s1 = hdr->seq;
                                if (s1 & 1) {
                                    Sleep(1);
                                    continue;
                                }
                                MemoryBarrier();
                                const uint32_t srcW = hdr->width;
                                const uint32_t srcH = hdr->height;
                                const size_t srcNv12Size = static_cast<size_t>(srcW) * srcH * 3 / 2;
                                if (srcW < 2 || srcH < 2 || (srcW & 1U) != 0 || (srcH & 1U) != 0 ||
                                    srcW > 3840 || srcH > 2160 || hdr->frameSize < srcNv12Size) {
                                    break;
                                }
                                const bool needsScale = (srcW != (uint32_t)m_width || srcH != (uint32_t)m_height);
                                if (needsScale && localSrcScratch.size() < srcNv12Size) {
                                    localSrcScratch.resize(srcNv12Size);
                                }
                                if (!needsScale) {
                                    memcpy(copyTarget, pSrc, nv12Size);
                                } else {
                                    memcpy(localSrcScratch.data(), pSrc, srcNv12Size);
                                }
                                MemoryBarrier();
                                if (hdr->seq == s1) {
                                    frameCopied = true;
                                    copiedW = srcW;
                                    copiedH = srcH;
                                    copiedScaled = needsScale;
                                    break;
                                }
                            }
                            if (frameCopied && copiedScaled) {
                                ScaleNV12(localSrcScratch.data(), static_cast<int>(copiedW), static_cast<int>(copiedH),
                                          copyTarget, m_width, m_height);
                            }
                        }
                    }

                    if (m_selectedSubtype == MEDIASUBTYPE_NV12) {
                        if (!frameCopied && !VcamIdleCardRenderer::instance().copyNv12(pDst, static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height))) {
                            memset(pDst, 0x10, (size_t)m_width * m_height);
                            memset(pDst + (size_t)m_width * m_height, 0x80, (size_t)m_width * m_height / 2);
                        }
                        pSample->SetActualDataLength((long)nv12Size);
                    } else if (m_selectedSubtype == MEDIASUBTYPE_I420_VCAM) {
                        if (frameCopied) {
                            const uint8_t* pSrcY = localNv12Scratch.data();
                            const uint8_t* pSrcUV = pSrcY + ((size_t)m_width * m_height);
                            ConvertNV12toI420(pSrcY, pSrcUV, pDst, m_width, m_height);
                        } else if (!VcamIdleCardRenderer::instance().copyI420(pDst, static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height))) {
                            memset(pDst, 0x10, (size_t)m_width * m_height);
                            memset(pDst + (size_t)m_width * m_height, 0x80, (size_t)m_width * m_height / 2);
                        }
                        pSample->SetActualDataLength((long)nv12Size);
                    } else if (m_selectedSubtype == MEDIASUBTYPE_YUY2) {
                        bool haveNv12 = frameCopied || VcamIdleCardRenderer::instance().copyNv12(localNv12Scratch.data(), static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height));
                        if (haveNv12) {
                            const uint8_t* pSrcY = localNv12Scratch.data();
                            const uint8_t* pSrcUV = pSrcY + ((size_t)m_width * m_height);
                            ConvertNV12toYUY2(pSrcY, pSrcUV, pDst, m_width, m_height);
                        } else {
                            for (size_t i = 0; i + 1 < yuy2Size; i += 2) {
                                pDst[i] = 0x10;
                                pDst[i + 1] = 0x80;
                            }
                        }
                        pSample->SetActualDataLength((long)yuy2Size);
                    } else if (m_selectedSubtype == MEDIASUBTYPE_RGB24) {
                        if (frameCopied) {
                            const uint8_t* pSrcY = localNv12Scratch.data();
                            const uint8_t* pSrcUV = pSrcY + ((size_t)m_width * m_height);
                            ConvertNV12toRGB24(pSrcY, pSrcUV, pDst, m_width, m_height);
                        } else if (!VcamIdleCardRenderer::instance().copyRgb24BottomUp(pDst, static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height))) {
                            memset(pDst, 0x00, rgbSize);
                        }
                        pSample->SetActualDataLength((long)rgbSize);
                    } else {
                        bool haveNv12 = frameCopied || VcamIdleCardRenderer::instance().copyNv12(localNv12Scratch.data(), static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height));
                        if (haveNv12) {
                            const uint8_t* pSrcY = localNv12Scratch.data();
                            const uint8_t* pSrcUV = pSrcY + ((size_t)m_width * m_height);
                            ConvertNV12toRGB32(pSrcY, pSrcUV, pDst, m_width, m_height);
                        } else {
                            memset(pDst, 0x00, rgb32Size);
                        }
                        pSample->SetActualDataLength((long)rgb32Size);
                    }

                    pSample->SetSyncPoint(TRUE);
                    pSample->SetPreroll(FALSE);

                    REFERENCE_TIME rtStart = m_frameCounter * m_avgTimePerFrame;
                    REFERENCE_TIME rtEnd = rtStart + m_avgTimePerFrame;
                    pSample->SetTime(&rtStart, &rtEnd);
                    m_frameCounter++;

                    HRESULT hrRecv = m_pInputPin->Receive(pSample);
                    if (hrRecv != S_OK) {
                        stopLoop = true;
                    }
                }
                pSample->Release();
                if (stopLoop) break;
            }
        }
    }
}