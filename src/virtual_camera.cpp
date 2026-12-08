#include "virtual_camera.hpp"
#include "vcam_idle_card.hpp"
#include "vcam_pixel_ops.hpp"
#include "vcam_driver_log.hpp"
#include <cstdio>

namespace {

HRESULT applyFrameServerStreamAttributes(IMFAttributes* attrs) {
    if (!attrs) return E_POINTER;
    HRESULT hr = attrs->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
    if (FAILED(hr)) return hr;
    hr = attrs->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
    if (FAILED(hr)) return hr;
    hr = attrs->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
    if (FAILED(hr)) return hr;
    hr = attrs->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
    return hr;
}

} // namespace

// =============================================================
// VirtualCamMediaStream
// =============================================================
VirtualCamMediaStream::VirtualCamMediaStream() {
    g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
}

VirtualCamMediaStream::~VirtualCamMediaStream() {
    Shutdown();
    g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
}

void VirtualCamMediaStream::closeSharedMemoryLocked() {
    setReaderActive(false);
    m_isWritableView = false;
    if (m_pSharedBuffer) {
        UnmapViewOfFile(m_pSharedBuffer);
        m_pSharedBuffer = nullptr;
    }
    if (m_hSharedMem) {
        CloseHandle(m_hSharedMem);
        m_hSharedMem = nullptr;
    }
    if (m_hFrameEvent) {
        CloseHandle(m_hFrameEvent);
        m_hFrameEvent = nullptr;
    }
}

bool VirtualCamMediaStream::openSharedMemory() {
    if (m_pSharedBuffer) return true;

    auto tryOpenMapName = [&](const char* memName, DWORD access, bool writable) -> bool {
        if (!memName || !memName[0] || m_pSharedBuffer) return m_pSharedBuffer != nullptr;
        HANDLE hMap = OpenFileMappingA(access, FALSE, memName);
        if (!hMap) return false;
        uint8_t* view = reinterpret_cast<uint8_t*>(MapViewOfFile(hMap, access, 0, 0, 0));
        if (!view) {
            CloseHandle(hMap);
            return false;
        }
        m_hSharedMem = hMap;
        m_pSharedBuffer = view;
        m_isWritableView = writable;
        return true;
    };

    auto tryOpenEventName = [&](const char* evtName) -> bool {
        if (!evtName || !evtName[0] || m_hFrameEvent) return m_hFrameEvent != nullptr;
        HANDLE hEvt = OpenEventA(SYNCHRONIZE, FALSE, evtName);
        if (!hEvt) return false;
        m_hFrameEvent = hEvt;
        return true;
    };

    const DWORD activeSess = WTSGetActiveConsoleSessionId();
    char activeSessMem[128] = {};
    char activeSessEvt[128] = {};
    if (activeSess != 0xFFFFFFFF) {
        snprintf(activeSessMem, sizeof(activeSessMem), "Session\\%lu\\MFVirtualCam_SharedMemory", static_cast<unsigned long>(activeSess));
        snprintf(activeSessEvt, sizeof(activeSessEvt), "Session\\%lu\\MFVirtualCam_FrameEvent", static_cast<unsigned long>(activeSess));
    }

    auto tryAllSessionVariants = [&](DWORD access, bool writable) {
        if (tryOpenMapName(MF_VCAM_MEM_NAME, access, writable)) return;
        if (activeSessMem[0] && tryOpenMapName(activeSessMem, access, writable)) return;
        for (DWORD s = 1; s <= 16; ++s) {
            if (s == activeSess) continue;
            char memBuf[128] = {};
            snprintf(memBuf, sizeof(memBuf), "Session\\%lu\\MFVirtualCam_SharedMemory", static_cast<unsigned long>(s));
            if (tryOpenMapName(memBuf, access, writable)) return;
        }
    };

    tryAllSessionVariants(FILE_MAP_ALL_ACCESS, true);
    if (!m_pSharedBuffer) {
        tryAllSessionVariants(FILE_MAP_READ, false);
    }

    if (!m_hFrameEvent) {
        if (!tryOpenEventName(MF_VCAM_EVENT_NAME) && !(activeSessEvt[0] && tryOpenEventName(activeSessEvt))) {
            for (DWORD s = 1; s <= 16; ++s) {
                if (s == activeSess) continue;
                char evtBuf[128] = {};
                snprintf(evtBuf, sizeof(evtBuf), "Session\\%lu\\MFVirtualCam_FrameEvent", static_cast<unsigned long>(s));
                if (tryOpenEventName(evtBuf)) break;
            }
        }
    }

    if (m_pSharedBuffer) {
        char logBuf[96] = {};
        snprintf(logBuf, sizeof(logBuf), "Opened SHM writable=%d event=%d", m_isWritableView ? 1 : 0, m_hFrameEvent ? 1 : 0);
        vcamDriverLog("MF", logBuf);
    }
    return m_pSharedBuffer != nullptr;
}

void VirtualCamMediaStream::setReaderActive(bool active) {
    if (!m_pSharedBuffer || !m_isWritableView) return;
    auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
    if (active && !m_countedReader) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(&hdr->activeReaders));
        m_countedReader = true;
    } else if (!active && m_countedReader) {
        for (;;) {
            LONG cur = static_cast<LONG>(hdr->activeReaders);
            if (cur <= 0) break;
            if (InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&hdr->activeReaders), cur - 1, cur) == cur) {
                break;
            }
        }
        m_countedReader = false;
    }
}

HRESULT VirtualCamMediaStream::Initialize(VirtualCamMediaSource* pSource, IMFStreamDescriptor* pSD) {
    if (!pSource || !pSD) return E_POINTER;
    std::lock_guard<std::mutex> lock(m_streamMutex);
    m_source = pSource;
    m_streamDescriptor = pSD;
    openSharedMemory();
    return MFCreateEventQueue(&m_eventQueue);
}

STDMETHODIMP VirtualCamMediaStream::GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->GetEvent(dwFlags, ppEvent);
}

STDMETHODIMP VirtualCamMediaStream::BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->BeginGetEvent(pCallback, punkState);
}

STDMETHODIMP VirtualCamMediaStream::EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->EndGetEvent(pResult, ppEvent);
}

STDMETHODIMP VirtualCamMediaStream::QueueEvent(MediaEventType met, REFGUID guidExtendedType, HRESULT hrStatus, const PROPVARIANT* pvValue) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
}

STDMETHODIMP VirtualCamMediaStream::GetMediaSource(IMFMediaSource** ppMediaSource) {
    if (!ppMediaSource) return E_POINTER;
    *ppMediaSource = nullptr;
    std::lock_guard<std::mutex> lock(m_streamMutex);
    if (m_isShutdown || !m_source) return MF_E_SHUTDOWN;
    *ppMediaSource = static_cast<IMFMediaSourceEx*>(m_source);
    (*ppMediaSource)->AddRef();
    return S_OK;
}

STDMETHODIMP VirtualCamMediaStream::GetStreamDescriptor(IMFStreamDescriptor** ppStreamDescriptor) {
    if (!ppStreamDescriptor) return E_POINTER;
    *ppStreamDescriptor = nullptr;
    std::lock_guard<std::mutex> lock(m_streamMutex);
    if (m_isShutdown || !m_streamDescriptor) return MF_E_SHUTDOWN;
    return m_streamDescriptor.CopyTo(ppStreamDescriptor);
}

HRESULT VirtualCamMediaStream::SetCurrentMediaType(IMFMediaType* pType) {
    if (!pType) return E_POINTER;
    std::lock_guard<std::mutex> lock(m_streamMutex);
    if (m_isShutdown || !m_streamDescriptor) return MF_E_SHUTDOWN;
    ComPtr<IMFMediaTypeHandler> pHandler;
    HRESULT hr = m_streamDescriptor->GetMediaTypeHandler(&pHandler);
    if (FAILED(hr) || !pHandler) return FAILED(hr) ? hr : E_UNEXPECTED;
    hr = pHandler->IsMediaTypeSupported(pType, nullptr);
    if (FAILED(hr)) return hr;
    return pHandler->SetCurrentMediaType(pType);
}

STDMETHODIMP VirtualCamMediaStream::RequestSample(IUnknown* pToken) {
    UINT32 targetW = 1280;
    UINT32 targetH = 720;
    UINT64 durationHns = 333333;
    ComPtr<IMFMediaEventQueue> eventQueue;
    HANDLE hFrameEvent = nullptr;

    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown) return MF_E_SHUTDOWN;
        eventQueue = m_eventQueue;

        if (m_pSharedBuffer) {
            const auto* hdr = reinterpret_cast<const MFVirtualCamHeader*>(m_pSharedBuffer);
            const uint64_t nowMs = GetTickCount64();
            const bool stale = (hdr->writerTick == 0 || (nowMs - hdr->writerTick) > 3000);
            if (stale && (nowMs - m_lastReopenAttemptMs) >= 500) {
                m_lastReopenAttemptMs = nowMs;
                closeSharedMemoryLocked();
            }
        }
        if (!m_pSharedBuffer) {
            openSharedMemory();
        }
        hFrameEvent = m_hFrameEvent;

        ComPtr<IMFMediaTypeHandler> pHandler;
        if (m_streamDescriptor && SUCCEEDED(m_streamDescriptor->GetMediaTypeHandler(&pHandler))) {
            ComPtr<IMFMediaType> pCurType;
            if (SUCCEEDED(pHandler->GetCurrentMediaType(&pCurType))) {
                MFGetAttributeSize(pCurType.Get(), MF_MT_FRAME_SIZE, &targetW, &targetH);
                UINT32 num = 30, den = 1;
                if (SUCCEEDED(MFGetAttributeRatio(pCurType.Get(), MF_MT_FRAME_RATE, &num, &den)) && num > 0) {
                    durationHns = (10000000ULL * den) / num;
                }
            }
        }
    }

    DWORD waitMs = static_cast<DWORD>((durationHns / 10000ULL));
    if (waitMs < 8) waitMs = 8;
    if (waitMs > 34) waitMs = 34;

    if (hFrameEvent) {
        WaitForSingleObject(hFrameEvent, waitMs);
    } else {
        Sleep(waitMs);
    }

    const DWORD frameSize = targetW * targetH * 3 / 2; // NV12
    ComPtr<IMFMediaBuffer> pBuffer;
    HRESULT hr = MFCreateMemoryBuffer(frameSize, &pBuffer);
    if (FAILED(hr)) return hr;

    BYTE* pDst = nullptr;
    hr = pBuffer->Lock(&pDst, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
        bool frameCopied = false;
        {
            std::lock_guard<std::mutex> lock(m_streamMutex);
            if (m_isShutdown) {
                pBuffer->Unlock();
                return MF_E_SHUTDOWN;
            }
            if (openSharedMemory() && m_pSharedBuffer) {
                auto* hdr = reinterpret_cast<MFVirtualCamHeader*>(m_pSharedBuffer);
                if (m_isWritableView) {
                    hdr->wantWidth = targetW;
                    hdr->wantHeight = targetH;
                    setReaderActive(true);
                }
                uint64_t now = GetTickCount64();
                bool isAlive = (hdr->writerTick != 0 && (now - hdr->writerTick) <= 3000);

                constexpr uint32_t kMaxShmWidth = 3840;
                constexpr uint32_t kMaxShmHeight = 2160;
                constexpr uint64_t kMaxShmFrameBytes = static_cast<uint64_t>(kMaxShmWidth) * kMaxShmHeight * 3ULL / 2ULL;

                if (isAlive && hdr->magic == 0x4D465643) {
                    const BYTE* pSrc = m_pSharedBuffer + sizeof(MFVirtualCamHeader);
                    for (int attempt = 0; attempt < 4; attempt++) {
                        int32_t s1 = hdr->seq;
                        if (s1 & 1) {
                            SwitchToThread();
                            continue;
                        }
                        MemoryBarrier();
                        const uint32_t srcW = hdr->width;
                        const uint32_t srcH = hdr->height;
                        const uint32_t srcFrameSize = hdr->frameSize;
                        const uint64_t srcNeededBytes = static_cast<uint64_t>(srcW) * srcH * 3ULL / 2ULL;
                        if (srcW < 2 || srcH < 2 || (srcW & 1U) != 0 || (srcH & 1U) != 0 ||
                            srcW > kMaxShmWidth || srcH > kMaxShmHeight ||
                            srcFrameSize > kMaxShmFrameBytes || srcFrameSize < srcNeededBytes) {
                            break;
                        }

                        const bool needsScale = (srcW != targetW || srcH != targetH || srcNeededBytes != frameSize);
                        if (needsScale) {
                            if (m_scaleScratch.size() < srcNeededBytes) {
                                m_scaleScratch.resize(static_cast<size_t>(srcNeededBytes));
                            }
                            memcpy(m_scaleScratch.data(), pSrc, static_cast<size_t>(srcNeededBytes));
                        } else {
                            memcpy(pDst, pSrc, frameSize);
                        }
                        MemoryBarrier();
                        if (hdr->seq == s1) {
                            if (needsScale) {
                                ScaleNV12(m_scaleScratch.data(), static_cast<int>(srcW), static_cast<int>(srcH),
                                          pDst, static_cast<int>(targetW), static_cast<int>(targetH));
                            }
                            m_lastFrameIndex = hdr->frameIndex;
                            frameCopied = true;
                            break;
                        }
                    }
                }
            }
        }

        if (!frameCopied) {
            if (!VcamIdleCardRenderer::instance().copyNv12(pDst, targetW, targetH)) {
                memset(pDst, 0x10, static_cast<size_t>(targetW) * targetH);
                memset(pDst + static_cast<size_t>(targetW) * targetH, 0x80, static_cast<size_t>(targetW) * targetH / 2);
            }
        }

        pBuffer->Unlock();
        pBuffer->SetCurrentLength(frameSize);
    }

    ComPtr<IMFSample> pSample;
    hr = MFCreateSample(&pSample);
    if (FAILED(hr)) return hr;

    pSample->AddBuffer(pBuffer.Get());
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !eventQueue) return MF_E_SHUTDOWN;
        LONGLONG sampleTime = MFGetSystemTime();
        if (sampleTime <= m_lastSampleTime) {
            sampleTime = m_lastSampleTime + 1;
        }
        m_lastSampleTime = sampleTime;
        pSample->SetSampleTime(sampleTime);
        pSample->SetSampleDuration(durationHns);
    }

    if (pToken) {
        pSample->SetUnknown(MFSampleExtension_Token, pToken);
    }

    return eventQueue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, pSample.Get());
}

HRESULT VirtualCamMediaStream::Start(const PROPVARIANT* pvarStartPosition) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        m_lastSampleTime = 0;
        m_streamState = MF_STREAM_STATE_RUNNING;
        openSharedMemory();
        setReaderActive(true);
        queue = m_eventQueue;
    }
    PROPVARIANT var{};
    PropVariantInit(&var);
    if (pvarStartPosition) {
        PropVariantCopy(&var, pvarStartPosition);
    } else {
        var.vt = VT_I8;
        var.hVal.QuadPart = 0;
    }
    HRESULT hr = queue->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &var);
    PropVariantClear(&var);
    return hr;
}

HRESULT VirtualCamMediaStream::Stop() {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        m_streamState = MF_STREAM_STATE_STOPPED;
        setReaderActive(false);
        queue = m_eventQueue;
    }
    return queue->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

STDMETHODIMP VirtualCamMediaStream::SetStreamState(MF_STREAM_STATE value) {
    ComPtr<IMFMediaEventQueue> queue;
    MF_STREAM_STATE prevState;
    {
        std::lock_guard<std::mutex> lock(m_streamMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        prevState = m_streamState;
        if (prevState == value) return S_OK;
        queue = m_eventQueue;
    }

    if (value == MF_STREAM_STATE_RUNNING) {
        return Start(nullptr);
    }
    if (value == MF_STREAM_STATE_STOPPED) {
        return Stop();
    }
    if (value == MF_STREAM_STATE_PAUSED) {
        {
            std::lock_guard<std::mutex> lock(m_streamMutex);
            if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
            m_streamState = MF_STREAM_STATE_PAUSED;
        }
        return queue->QueueEventParamVar(MEStreamPaused, GUID_NULL, S_OK, nullptr);
    }
    return E_INVALIDARG;
}

STDMETHODIMP VirtualCamMediaStream::GetStreamState(MF_STREAM_STATE* value) {
    if (!value) return E_POINTER;
    std::lock_guard<std::mutex> lock(m_streamMutex);
    if (m_isShutdown) return MF_E_SHUTDOWN;
    *value = m_streamState;
    return S_OK;
}

STDMETHODIMP VirtualCamMediaStream::KsProperty(PKSPROPERTY Property, ULONG PropertyLength, LPVOID PropertyData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Property; (void)PropertyLength; (void)PropertyData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

STDMETHODIMP VirtualCamMediaStream::KsMethod(PKSMETHOD Method, ULONG MethodLength, LPVOID MethodData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Method; (void)MethodLength; (void)MethodData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

STDMETHODIMP VirtualCamMediaStream::KsEvent(PKSEVENT Event, ULONG EventLength, LPVOID EventData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Event; (void)EventLength; (void)EventData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

HRESULT VirtualCamMediaStream::Shutdown() {
    std::lock_guard<std::mutex> lock(m_streamMutex);
    m_isShutdown = true;
    m_streamState = MF_STREAM_STATE_STOPPED;
    closeSharedMemoryLocked();
    if (m_eventQueue) {
        m_eventQueue->Shutdown();
        m_eventQueue.Reset();
    }
    m_streamDescriptor.Reset();
    m_source = nullptr;
    return S_OK;
}

// =============================================================
// VirtualCamMediaSource
// =============================================================
VirtualCamMediaSource::VirtualCamMediaSource() {
    g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
}

VirtualCamMediaSource::~VirtualCamMediaSource() {
    Shutdown();
    g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
}

HRESULT VirtualCamMediaSource::Initialize(IMFAttributes* pActivateAttrs) {
    HRESULT hr = MFCreateEventQueue(&m_eventQueue);
    if (FAILED(hr)) {
        vcamDriverLogHr("MF", "MFCreateEventQueue failed", hr);
        return hr;
    }

    hr = MFCreateAttributes(&m_sourceAttrs, 8);
    if (FAILED(hr)) return hr;
    m_sourceAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    m_sourceAttrs->SetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, L"VirtualCam Win11 Camera");
    if (pActivateAttrs) {
        PROPVARIANT assocVar{};
        PropVariantInit(&assocVar);
        if (SUCCEEDED(pActivateAttrs->GetItem(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES, &assocVar))) {
            m_sourceAttrs->SetItem(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES, assocVar);
            PropVariantClear(&assocVar);
        }
    }

    hr = MFCreateAttributes(&m_streamAttrs, 8);
    if (FAILED(hr)) return hr;
    hr = applyFrameServerStreamAttributes(m_streamAttrs.Get());
    if (FAILED(hr)) return hr;

    struct ResSpec { UINT32 w, h, fps; };
    const ResSpec resList[5] = {
        { 1280,  720, 30 },
        { 1920, 1080, 30 },
        { 1920, 1080, 60 },
        { 1280,  720, 60 },
        {  640,  360, 30 }
    };

    ComPtr<IMFMediaType> pTypes[5];
    IMFMediaType* rawTypes[5] = { nullptr };

    for (int i = 0; i < 5; ++i) {
        hr = MFCreateMediaType(&pTypes[i]);
        if (FAILED(hr)) return hr;
        pTypes[i]->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pTypes[i]->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        pTypes[i]->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        pTypes[i]->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        pTypes[i]->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        pTypes[i]->SetUINT32(MF_MT_DEFAULT_STRIDE, resList[i].w);
        pTypes[i]->SetUINT32(MF_MT_SAMPLE_SIZE, resList[i].w * resList[i].h * 3 / 2);
        MFSetAttributeSize(pTypes[i].Get(), MF_MT_FRAME_SIZE, resList[i].w, resList[i].h);
        MFSetAttributeRatio(pTypes[i].Get(), MF_MT_FRAME_RATE, resList[i].fps, 1);
        MFSetAttributeRatio(pTypes[i].Get(), MF_MT_FRAME_RATE_RANGE_MIN, 15, 1);
        MFSetAttributeRatio(pTypes[i].Get(), MF_MT_FRAME_RATE_RANGE_MAX, 60, 1);
        MFSetAttributeRatio(pTypes[i].Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        rawTypes[i] = pTypes[i].Get();
    }

    ComPtr<IMFStreamDescriptor> pSD;
    hr = MFCreateStreamDescriptor(0, 5, rawTypes, &pSD);
    if (FAILED(hr)) {
        vcamDriverLogHr("MF", "MFCreateStreamDescriptor failed", hr);
        return hr;
    }

    hr = applyFrameServerStreamAttributes(pSD.Get());
    if (FAILED(hr)) return hr;

    ComPtr<IMFMediaTypeHandler> pHandler;
    if (SUCCEEDED(pSD->GetMediaTypeHandler(&pHandler))) {
        pHandler->SetCurrentMediaType(pTypes[0].Get()); // Default 1280x720 @ 30fps
    }

    IMFStreamDescriptor* streamDescriptors[1] = { pSD.Get() };
    hr = MFCreatePresentationDescriptor(1, streamDescriptors, &m_presDescriptor);
    if (FAILED(hr)) return hr;

    m_presDescriptor->SelectStream(0);

    m_stream = Microsoft::WRL::Make<VirtualCamMediaStream>();
    if (!m_stream) return E_OUTOFMEMORY;
    hr = m_stream->Initialize(this, pSD.Get());
    if (SUCCEEDED(hr)) {
        vcamDriverLog("MF", "VirtualCamMediaSource initialized");
    } else {
        vcamDriverLogHr("MF", "VirtualCamMediaStream::Initialize failed", hr);
    }
    return hr;
}

STDMETHODIMP VirtualCamMediaSource::GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->GetEvent(dwFlags, ppEvent);
}

STDMETHODIMP VirtualCamMediaSource::BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->BeginGetEvent(pCallback, punkState);
}

STDMETHODIMP VirtualCamMediaSource::EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->EndGetEvent(pResult, ppEvent);
}

STDMETHODIMP VirtualCamMediaSource::QueueEvent(MediaEventType met, REFGUID guidExtendedType, HRESULT hrStatus, const PROPVARIANT* pvValue) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        queue = m_eventQueue;
    }
    return queue->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
}

STDMETHODIMP VirtualCamMediaSource::GetCharacteristics(DWORD* pdwCharacteristics) {
    if (!pdwCharacteristics) return E_POINTER;
    std::lock_guard<std::mutex> lock(m_sourceMutex);
    if (m_isShutdown) return MF_E_SHUTDOWN;
    *pdwCharacteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

STDMETHODIMP VirtualCamMediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** ppPresentationDescriptor) {
    if (!ppPresentationDescriptor) return E_POINTER;
    *ppPresentationDescriptor = nullptr;
    ComPtr<IMFPresentationDescriptor> pd;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown) return MF_E_SHUTDOWN;
        if (!m_presDescriptor) return E_UNEXPECTED;
        pd = m_presDescriptor;
    }
    return pd->Clone(ppPresentationDescriptor);
}

STDMETHODIMP VirtualCamMediaSource::Start(IMFPresentationDescriptor* pPresentationDescriptor, const GUID* pguidTimeFormat, const PROPVARIANT* pvarStartPosition) {
    if (pguidTimeFormat && *pguidTimeFormat != GUID_NULL) {
        return MF_E_UNSUPPORTED_TIME_FORMAT;
    }

    ComPtr<VirtualCamMediaStream> stream;
    ComPtr<IMFMediaEventQueue> queue;
    bool alreadyStarted = false;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        stream = m_stream;
        queue = m_eventQueue;
        alreadyStarted = m_streamStartedOnce;
        m_streamStartedOnce = true;
    }

    if (pPresentationDescriptor && stream) {
        DWORD count = 0;
        if (SUCCEEDED(pPresentationDescriptor->GetStreamDescriptorCount(&count)) && count > 0) {
            BOOL selected = FALSE;
            ComPtr<IMFStreamDescriptor> pClientSD;
            if (SUCCEEDED(pPresentationDescriptor->GetStreamDescriptorByIndex(0, &selected, &pClientSD)) && selected && pClientSD) {
                ComPtr<IMFMediaTypeHandler> pClientHandler;
                ComPtr<IMFMediaType> pClientType;
                if (SUCCEEDED(pClientSD->GetMediaTypeHandler(&pClientHandler)) &&
                    SUCCEEDED(pClientHandler->GetCurrentMediaType(&pClientType)) && pClientType) {
                    HRESULT hrType = stream->SetCurrentMediaType(pClientType.Get());
                    if (FAILED(hrType)) {
                        vcamDriverLogHr("MF", "SetCurrentMediaType from Start PD rejected", hrType);
                        return hrType;
                    }
                }
            }
        }
    }

    PROPVARIANT startVar{};
    PropVariantInit(&startVar);
    if (pvarStartPosition) {
        PropVariantCopy(&startVar, pvarStartPosition);
    } else {
        startVar.vt = VT_I8;
        startVar.hVal.QuadPart = 0;
    }

    if (stream) {
        queue->QueueEventParamUnk(alreadyStarted ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK, static_cast<IMFMediaStream2*>(stream.Get()));
        stream->Start(&startVar);
    }
    vcamDriverLog("MF", "VirtualCamMediaSource::Start");
    HRESULT hr = queue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &startVar);
    PropVariantClear(&startVar);
    return hr;
}

STDMETHODIMP VirtualCamMediaSource::Stop() {
    ComPtr<VirtualCamMediaStream> stream;
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown || !m_eventQueue) return MF_E_SHUTDOWN;
        stream = m_stream;
        queue = m_eventQueue;
    }
    if (stream) stream->Stop();
    vcamDriverLog("MF", "VirtualCamMediaSource::Stop");
    return queue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
}

STDMETHODIMP VirtualCamMediaSource::Pause() {
    std::lock_guard<std::mutex> lock(m_sourceMutex);
    if (m_isShutdown) return MF_E_SHUTDOWN;
    return MF_E_INVALID_STATE_TRANSITION;
}

STDMETHODIMP VirtualCamMediaSource::Shutdown() {
    ComPtr<VirtualCamMediaStream> stream;
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (m_isShutdown) return S_OK;
        m_isShutdown = true;
        stream = std::move(m_stream);
        queue = std::move(m_eventQueue);
        m_presDescriptor.Reset();
        m_sourceAttrs.Reset();
        m_streamAttrs.Reset();
    }
    if (stream) {
        stream->Shutdown();
    }
    if (queue) {
        queue->Shutdown();
    }
    vcamDriverLog("MF", "VirtualCamMediaSource::Shutdown");
    return S_OK;
}

STDMETHODIMP VirtualCamMediaSource::GetSourceAttributes(IMFAttributes** ppAttributes) {
    if (!ppAttributes) return E_POINTER;
    *ppAttributes = nullptr;
    std::lock_guard<std::mutex> lock(m_sourceMutex);
    if (m_isShutdown || !m_sourceAttrs) return MF_E_SHUTDOWN;
    return m_sourceAttrs.CopyTo(ppAttributes);
}

STDMETHODIMP VirtualCamMediaSource::GetStreamAttributes(DWORD dwStreamIdentifier, IMFAttributes** ppAttributes) {
    if (!ppAttributes) return E_POINTER;
    *ppAttributes = nullptr;
    if (dwStreamIdentifier != 0) return MF_E_INVALIDSTREAMNUMBER;
    std::lock_guard<std::mutex> lock(m_sourceMutex);
    if (m_isShutdown || !m_streamAttrs) return MF_E_SHUTDOWN;
    return m_streamAttrs.CopyTo(ppAttributes);
}

STDMETHODIMP VirtualCamMediaSource::SetD3DManager(IUnknown* pManager) {
    (void)pManager;
    return S_OK;
}

STDMETHODIMP VirtualCamMediaSource::GetService(REFGUID guidService, REFIID riid, LPVOID* ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;
    if (guidService == MF_MEDIASOURCE_SERVICE || guidService == GUID_NULL) {
        return QueryInterface(riid, ppvObject);
    }
    return MF_E_UNSUPPORTED_SERVICE;
}

STDMETHODIMP VirtualCamMediaSource::KsProperty(PKSPROPERTY Property, ULONG PropertyLength, LPVOID PropertyData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Property; (void)PropertyLength; (void)PropertyData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

STDMETHODIMP VirtualCamMediaSource::KsMethod(PKSMETHOD Method, ULONG MethodLength, LPVOID MethodData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Method; (void)MethodLength; (void)MethodData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

STDMETHODIMP VirtualCamMediaSource::KsEvent(PKSEVENT Event, ULONG EventLength, LPVOID EventData, ULONG DataLength, ULONG* BytesReturned) {
    (void)Event; (void)EventLength; (void)EventData; (void)DataLength;
    if (BytesReturned) *BytesReturned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

// =============================================================
// VirtualCamMFActivate
// =============================================================
VirtualCamMFActivate::VirtualCamMFActivate() {
    g_vcamComRefCount.fetch_add(1, std::memory_order_relaxed);
}

VirtualCamMFActivate::~VirtualCamMFActivate() {
    ShutdownObject();
    g_vcamComRefCount.fetch_sub(1, std::memory_order_relaxed);
}

HRESULT VirtualCamMFActivate::Initialize() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_attrs) return S_OK;
    HRESULT hr = MFCreateAttributes(&m_attrs, 8);
    if (SUCCEEDED(hr) && m_attrs) {
        m_attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        m_attrs->SetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, L"VirtualCam Win11 Camera");
    }
    return hr;
}

STDMETHODIMP VirtualCamMFActivate::GetItem(REFGUID guidKey, PROPVARIANT* pValue) { return m_attrs ? m_attrs->GetItem(guidKey, pValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetItemType(REFGUID guidKey, MF_ATTRIBUTE_TYPE* pType) { return m_attrs ? m_attrs->GetItemType(guidKey, pType) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::CompareItem(REFGUID guidKey, REFPROPVARIANT Value, BOOL* pbResult) { return m_attrs ? m_attrs->CompareItem(guidKey, Value, pbResult) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::Compare(IMFAttributes* pTheirs, MF_ATTRIBUTES_MATCH_TYPE MatchType, BOOL* pbResult) { return m_attrs ? m_attrs->Compare(pTheirs, MatchType, pbResult) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetUINT32(REFGUID guidKey, UINT32* punValue) { return m_attrs ? m_attrs->GetUINT32(guidKey, punValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetUINT64(REFGUID guidKey, UINT64* punValue) { return m_attrs ? m_attrs->GetUINT64(guidKey, punValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetDouble(REFGUID guidKey, double* pfValue) { return m_attrs ? m_attrs->GetDouble(guidKey, pfValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetGUID(REFGUID guidKey, GUID* pguidValue) { return m_attrs ? m_attrs->GetGUID(guidKey, pguidValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetStringLength(REFGUID guidKey, UINT32* pcchLength) { return m_attrs ? m_attrs->GetStringLength(guidKey, pcchLength) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetString(REFGUID guidKey, LPWSTR pwszValue, UINT32 cchBufSize, UINT32* pcchLength) { return m_attrs ? m_attrs->GetString(guidKey, pwszValue, cchBufSize, pcchLength) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetAllocatedString(REFGUID guidKey, LPWSTR* ppwszValue, UINT32* pcchLength) { return m_attrs ? m_attrs->GetAllocatedString(guidKey, ppwszValue, pcchLength) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetBlobSize(REFGUID guidKey, UINT32* pcbBlobSize) { return m_attrs ? m_attrs->GetBlobSize(guidKey, pcbBlobSize) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetBlob(REFGUID guidKey, UINT8* pBuf, UINT32 cbBufSize, UINT32* pcbBlobSize) { return m_attrs ? m_attrs->GetBlob(guidKey, pBuf, cbBufSize, pcbBlobSize) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetAllocatedBlob(REFGUID guidKey, UINT8** ppBuf, UINT32* pcbSize) { return m_attrs ? m_attrs->GetAllocatedBlob(guidKey, ppBuf, pcbSize) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetUnknown(REFGUID guidKey, REFIID riid, LPVOID* ppv) { return m_attrs ? m_attrs->GetUnknown(guidKey, riid, ppv) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetItem(REFGUID guidKey, REFPROPVARIANT Value) { return m_attrs ? m_attrs->SetItem(guidKey, Value) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::DeleteItem(REFGUID guidKey) { return m_attrs ? m_attrs->DeleteItem(guidKey) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::DeleteAllItems() { return m_attrs ? m_attrs->DeleteAllItems() : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetUINT32(REFGUID guidKey, UINT32 unValue) { return m_attrs ? m_attrs->SetUINT32(guidKey, unValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetUINT64(REFGUID guidKey, UINT64 unValue) { return m_attrs ? m_attrs->SetUINT64(guidKey, unValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetDouble(REFGUID guidKey, double fValue) { return m_attrs ? m_attrs->SetDouble(guidKey, fValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetGUID(REFGUID guidKey, REFGUID guidValue) { return m_attrs ? m_attrs->SetGUID(guidKey, guidValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetString(REFGUID guidKey, LPCWSTR wszValue) { return m_attrs ? m_attrs->SetString(guidKey, wszValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetBlob(REFGUID guidKey, const UINT8* pBuf, UINT32 cbBufSize) { return m_attrs ? m_attrs->SetBlob(guidKey, pBuf, cbBufSize) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::SetUnknown(REFGUID guidKey, IUnknown* pUnknown) { return m_attrs ? m_attrs->SetUnknown(guidKey, pUnknown) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::LockStore() { return m_attrs ? m_attrs->LockStore() : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::UnlockStore() { return m_attrs ? m_attrs->UnlockStore() : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetCount(UINT32* pcItems) { return m_attrs ? m_attrs->GetCount(pcItems) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::GetItemByIndex(UINT32 unIndex, GUID* pguidKey, PROPVARIANT* pValue) { return m_attrs ? m_attrs->GetItemByIndex(unIndex, pguidKey, pValue) : E_UNEXPECTED; }
STDMETHODIMP VirtualCamMFActivate::CopyAllItems(IMFAttributes* pDest) { return m_attrs ? m_attrs->CopyAllItems(pDest) : E_UNEXPECTED; }

STDMETHODIMP VirtualCamMFActivate::ActivateObject(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    ComPtr<VirtualCamMediaSource> src;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_source) {
            auto created = Microsoft::WRL::Make<VirtualCamMediaSource>();
            if (!created) return E_OUTOFMEMORY;
            HRESULT hr = created->Initialize(m_attrs.Get());
            if (FAILED(hr)) {
                vcamDriverLogHr("MF", "ActivateObject Initialize failed", hr);
                return hr;
            }
            m_source = created;
        }
        src = m_source;
    }

    HRESULT hr = src->QueryInterface(riid, ppv);
    if (FAILED(hr)) {
        vcamDriverLogHr("MF", "ActivateObject QueryInterface failed", hr);
    } else {
        vcamDriverLog("MF", "ActivateObject succeeded");
    }
    return hr;
}

STDMETHODIMP VirtualCamMFActivate::ShutdownObject() {
    ComPtr<VirtualCamMediaSource> src;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        src = std::move(m_source);
    }
    if (src) {
        return src->Shutdown();
    }
    return S_OK;
}

STDMETHODIMP VirtualCamMFActivate::DetachObject() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_source.Reset();
    return S_OK;
}
