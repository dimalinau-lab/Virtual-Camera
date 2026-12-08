#pragma once

#include <winsock2.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "frame_overlay_pip.hpp"
#include "tcp_receiver.hpp"
#include "nvdec_decoder.hpp"

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

struct SecondaryCameraInfo {
    std::string id;   // UTF-8 symbolic link
    std::string name; // UTF-8 friendly name
};

/**
 * Захват второй физической камеры ПК (USB-вебка / документ-камера) через Windows Media Foundation
 * напрямую в NV12 для режима «Вторая камера» (PiP).
 */
class SecondaryCameraCapture {
public:
    static SecondaryCameraCapture& instance() {
        static SecondaryCameraCapture inst;
        return inst;
    }

    static std::string wideToUtf8(const wchar_t* w) {
        if (!w || !w[0]) return "";
        int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1) return "";
        std::string out(static_cast<size_t>(len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len, nullptr, nullptr);
        return out;
    }

    static std::wstring utf8ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (len <= 1) return L"";
        std::wstring out(static_cast<size_t>(len - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
        return out;
    }

    static std::vector<SecondaryCameraInfo> enumerateCameras() {
        std::vector<SecondaryCameraInfo> result;

        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool didCo = (hrCo == S_OK || hrCo == S_FALSE);
        HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        bool didMf = SUCCEEDED(hrMf);

        if (didMf) {
            Microsoft::WRL::ComPtr<IMFAttributes> pAttr;
            if (SUCCEEDED(MFCreateAttributes(&pAttr, 1))) {
                pAttr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
                IMFActivate** ppDevices = nullptr;
                UINT32 count = 0;
                if (SUCCEEDED(MFEnumDeviceSources(pAttr.Get(), &ppDevices, &count)) && ppDevices) {
                    for (UINT32 i = 0; i < count; ++i) {
                        LPWSTR pName = nullptr;
                        UINT32 cchName = 0;
                        LPWSTR pLink = nullptr;
                        UINT32 cchLink = 0;
                        std::string nameStr;
                        std::string linkStr;
                        if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &pName, &cchName)) && pName) {
                            nameStr = wideToUtf8(pName);
                            CoTaskMemFree(pName);
                        }
                        if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &pLink, &cchLink)) && pLink) {
                            linkStr = wideToUtf8(pLink);
                            CoTaskMemFree(pLink);
                        }
                        ppDevices[i]->Release();

                        // Исключаем саму VirtualCam Native чтобы не было бесконечной рекурсии
                        if (nameStr.find("VirtualCam") != std::string::npos) continue;
                        if (!linkStr.empty() && !nameStr.empty()) {
                            result.push_back({ linkStr, nameStr });
                        }
                    }
                    CoTaskMemFree(ppDevices);
                }
            }
            MFShutdown();
        }
        if (didCo) CoUninitialize();
        return result;
    }

    bool start(const std::string& symbolicLink) {
        stop();
        if (symbolicLink.empty()) return false;
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            m_activeDeviceId = symbolicLink;
        }
        m_running.store(true);
        m_thread = std::thread(&SecondaryCameraCapture::captureLoop, this, symbolicLink);
        return true;
    }

    void stop() {
        m_running.store(false);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        std::lock_guard<std::mutex> lock(m_mtx);
        m_activeDeviceId.clear();
    }

    std::string getActiveDeviceId() {
        std::lock_guard<std::mutex> lock(m_mtx);
        return m_activeDeviceId;
    }

    bool isRunning() const { return m_running.load(); }

private:
    SecondaryCameraCapture() = default;
    ~SecondaryCameraCapture() { stop(); }

    void captureLoop(std::string symbolicLink) {
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool didCo = (hrCo == S_OK || hrCo == S_FALSE);
        HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        bool didMf = SUCCEEDED(hrMf);

        if (didMf) {
            Microsoft::WRL::ComPtr<IMFAttributes> pAttr;
            Microsoft::WRL::ComPtr<IMFMediaSource> pSource;
            if (SUCCEEDED(MFCreateAttributes(&pAttr, 2))) {
                pAttr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
                std::wstring wLink = utf8ToWide(symbolicLink);
                pAttr->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wLink.c_str());
                MFCreateDeviceSource(pAttr.Get(), &pSource);
            }

            Microsoft::WRL::ComPtr<IMFAttributes> pReaderAttr;
            Microsoft::WRL::ComPtr<IMFSourceReader> pReader;
            if (pSource && SUCCEEDED(MFCreateAttributes(&pReaderAttr, 1))) {
                pReaderAttr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
                MFCreateSourceReaderFromMediaSource(pSource.Get(), pReaderAttr.Get(), &pReader);
            }

            if (pReader) {
                Microsoft::WRL::ComPtr<IMFMediaType> pOutType;
                if (SUCCEEDED(MFCreateMediaType(&pOutType))) {
                    pOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                    pOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                    pReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, pOutType.Get());
                }

                UINT32 camW = 640, camH = 360;
                Microsoft::WRL::ComPtr<IMFMediaType> pCurType;
                if (SUCCEEDED(pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pCurType))) {
                    MFGetAttributeSize(pCurType.Get(), MF_MT_FRAME_SIZE, &camW, &camH);
                }
                camW &= ~1u;
                camH &= ~1u;

                while (m_running.load()) {
                    DWORD streamIdx = 0, flags = 0;
                    LONGLONG ts = 0;
                    Microsoft::WRL::ComPtr<IMFSample> pSample;
                    HRESULT hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &pSample);
                    if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
                    if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                        Microsoft::WRL::ComPtr<IMFMediaType> pNewType;
                        if (SUCCEEDED(pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pNewType))) {
                            MFGetAttributeSize(pNewType.Get(), MF_MT_FRAME_SIZE, &camW, &camH);
                            camW &= ~1u;
                            camH &= ~1u;
                        }
                    }
                    if (!pSample || camW < 16 || camH < 16) continue;

                    Microsoft::WRL::ComPtr<IMFMediaBuffer> pBuf;
                    if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuf)) && pBuf) {
                        BYTE* pData = nullptr;
                        DWORD curLen = 0;
                        const size_t needed = static_cast<size_t>(camW) * camH * 3 / 2;
                        if (SUCCEEDED(pBuf->Lock(&pData, nullptr, &curLen)) && pData) {
                            if (curLen >= needed) {
                                FrameOverlayPipCompositor::instance().updateSecondaryNv12Frame(pData, static_cast<int>(camW), static_cast<int>(camH));
                            }
                            pBuf->Unlock();
                        }
                    }
                }
            }
            if (pSource) pSource->Shutdown();
            MFShutdown();
        }
        if (didCo) CoUninitialize();
    }

    std::atomic<bool> m_running{ false };
    std::thread m_thread;
    std::mutex m_mtx;
    std::string m_activeDeviceId;
};

/**
 * Менеджер неограниченного числа дополнительных камер:
 * - любое количество физических камер ПК (Media Foundation)
 * - любое количество дополнительных смартфонов по Wi-Fi (отдельный TcpReceiver + NvdecDecoder на каждый телефон)
 */
class ExtraCameraManager {
public:
    // Возвращает {ok, authToken}
    using PhoneConnectHook = std::function<std::pair<bool, std::string>(const std::string& ip, const std::string& name)>;

    static ExtraCameraManager& instance() {
        static ExtraCameraManager inst;
        return inst;
    }

    void setPhoneConnectHook(PhoneConnectHook hook) {
        std::lock_guard<std::mutex> lock(m_mtx);
        m_phoneConnectHook = std::move(hook);
    }

    std::string addLayer(const std::string& sourceType, const std::string& sourceId,
                         const std::string& name, int corner = 0, int scalePct = 28) {
        if (sourceId.empty() || (sourceType != "pc" && sourceType != "phone")) return "";

        // Если эту же физическую USB-вебку только что удалили — дожидаемся освобождения IMFMediaSource
        if (sourceType == "pc") {
            std::vector<std::shared_ptr<Worker>> matchingRetired;
            {
                std::lock_guard<std::mutex> lock(m_retireMtx);
                auto it = m_retiredWorkers.begin();
                while (it != m_retiredWorkers.end()) {
                    if ((*it)->sourceType == "pc" && (*it)->sourceId == sourceId) {
                        matchingRetired.push_back(*it);
                        it = m_retiredWorkers.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (auto& rw : matchingRetired) {
                rw->running.store(false);
                if (rw->thread.joinable()) rw->thread.join();
            }
        }

        const uint64_t seq = m_nextSeq.fetch_add(1, std::memory_order_relaxed);
        const std::string layerId = "cam_" + std::to_string(seq);

        FrameOverlayPipCompositor::instance().addOrUpdateLayer(
            layerId, sourceType, sourceId, name.empty() ? sourceId : name, corner, scalePct, true);

        auto worker = std::make_shared<Worker>();
        worker->id = layerId;
        worker->sourceType = sourceType;
        worker->sourceId = sourceId;
        worker->name = name.empty() ? sourceId : name;
        worker->running.store(true);
        if (sourceType == "phone") {
            // Создаём receiver ДО запуска потока, чтобы исключить гонку данных с removeLayer()/stopAll()
            worker->receiver = std::make_shared<TcpReceiver>();
            worker->receiver->setSecondaryMode(true);
        }

        {
            std::lock_guard<std::mutex> lock(m_mtx);
            m_workers[layerId] = worker;
        }

        if (sourceType == "pc") {
            worker->thread = std::thread(&ExtraCameraManager::pcCameraLoop, this, worker);
        } else {
            worker->thread = std::thread(&ExtraCameraManager::phoneCameraLoop, this, worker);
        }
        return layerId;
    }

    bool removeLayer(const std::string& layerId) {
        std::shared_ptr<Worker> worker;
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            auto it = m_workers.find(layerId);
            if (it != m_workers.end()) {
                worker = it->second;
                m_workers.erase(it);
            }
        }
        bool removed = FrameOverlayPipCompositor::instance().removeLayer(layerId);
        if (worker) {
            worker->running.store(false);
            if (worker->receiver) {
                worker->receiver->stop();
            }
            // Не блокируем HTTP/UI поток на случай, если фоновый поток ждёт HTTP-таймаут оффлайн телефона
            if (worker->thread.joinable()) {
                std::lock_guard<std::mutex> lock(m_retireMtx);
                m_retiredWorkers.push_back(worker);
                // Периодически собираем уже завершившиеся потоки
                cleanupFinishedRetiredLocked();
            }
        }
        return removed;
    }

    void removeLayersBySource(const std::string& sourceType, const std::string& sourceId) {
        std::vector<std::string> ids;
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            for (const auto& kv : m_workers) {
                if (kv.second->sourceType == sourceType && kv.second->sourceId == sourceId) {
                    ids.push_back(kv.first);
                }
            }
        }
        for (const auto& id : ids) {
            removeLayer(id);
        }
    }

    std::string getSourceIdForLayer(const std::string& layerId, std::string* outSourceType = nullptr) {
        std::lock_guard<std::mutex> lock(m_mtx);
        auto it = m_workers.find(layerId);
        if (it == m_workers.end()) return "";
        if (outSourceType) *outSourceType = it->second->sourceType;
        return it->second->sourceId;
    }

    void stopAll() {
        std::vector<std::shared_ptr<Worker>> all;
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            for (auto& kv : m_workers) {
                all.push_back(kv.second);
            }
            m_workers.clear();
        }
        for (auto& w : all) {
            w->running.store(false);
            if (w->receiver) w->receiver->stop();
        }
        for (auto& w : all) {
            if (w->thread.joinable()) w->thread.join();
            FrameOverlayPipCompositor::instance().removeLayer(w->id);
        }
        std::vector<std::shared_ptr<Worker>> retired;
        {
            std::lock_guard<std::mutex> lock(m_retireMtx);
            retired.swap(m_retiredWorkers);
        }
        for (auto& w : retired) {
            w->running.store(false);
            if (w->receiver) w->receiver->stop();
            if (w->thread.joinable()) w->thread.join();
        }
    }

private:
    struct Worker {
        std::string id;
        std::string sourceType;
        std::string sourceId;
        std::string name;
        std::atomic<bool> running{ false };
        std::atomic<bool> finished{ false };
        std::shared_ptr<TcpReceiver> receiver;
        std::thread thread;
    };

    void cleanupFinishedRetiredLocked() {
        auto it = m_retiredWorkers.begin();
        while (it != m_retiredWorkers.end()) {
            if ((*it)->finished.load()) {
                if ((*it)->thread.joinable()) (*it)->thread.join();
                it = m_retiredWorkers.erase(it);
            } else {
                ++it;
            }
        }
    }

    ExtraCameraManager() = default;
    ~ExtraCameraManager() { stopAll(); }

    static bool isConfigHevc(const uint8_t* data, size_t len) {
        if (!data || len < 5) return true;
        for (size_t i = 0; i + 4 < len; ++i) {
            size_t sc = 0;
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) sc = 3;
            else if (i + 5 < len && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) sc = 4;
            if (sc > 0) {
                uint8_t b = data[i + sc];
                int hevcType = (b >> 1) & 0x3F;
                if (hevcType == 32 || hevcType == 33 || hevcType == 34) return true;
                int h264Type = b & 0x1F;
                if (h264Type == 7 || h264Type == 8) return false;
            }
        }
        return true;
    }

    static bool avFrameToNv12(const AVFrame* f, std::vector<uint8_t>& outNv12, int& outW, int& outH) {
        if (!f || f->width < 16 || f->height < 16) return false;
        const int w = f->width & ~1;
        const int h = f->height & ~1;
        const size_t ySize = static_cast<size_t>(w) * h;
        const size_t uvSize = ySize / 2;
        outNv12.resize(ySize + uvSize);

        if (f->format == AV_PIX_FMT_NV12) {
            for (int y = 0; y < h; ++y) {
                memcpy(outNv12.data() + static_cast<size_t>(y) * w,
                       f->data[0] + static_cast<size_t>(y) * f->linesize[0], w);
            }
            const int halfH = h / 2;
            uint8_t* dstUV = outNv12.data() + ySize;
            for (int y = 0; y < halfH; ++y) {
                memcpy(dstUV + static_cast<size_t>(y) * w,
                       f->data[1] + static_cast<size_t>(y) * f->linesize[1], w);
            }
            outW = w;
            outH = h;
            return true;
        }
        if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
            for (int y = 0; y < h; ++y) {
                memcpy(outNv12.data() + static_cast<size_t>(y) * w,
                       f->data[0] + static_cast<size_t>(y) * f->linesize[0], w);
            }
            const int halfH = h / 2;
            const int halfW = w / 2;
            uint8_t* dstUV = outNv12.data() + ySize;
            for (int y = 0; y < halfH; ++y) {
                const uint8_t* uRow = f->data[1] + static_cast<size_t>(y) * f->linesize[1];
                const uint8_t* vRow = f->data[2] + static_cast<size_t>(y) * f->linesize[2];
                uint8_t* dRow = dstUV + static_cast<size_t>(y) * w;
                for (int x = 0; x < halfW; ++x) {
                    dRow[x * 2] = uRow[x];
                    dRow[x * 2 + 1] = vRow[x];
                }
            }
            outW = w;
            outH = h;
            return true;
        }
        return false;
    }

    void pcCameraLoop(std::shared_ptr<Worker> worker) {
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool didCo = (hrCo == S_OK || hrCo == S_FALSE);
        HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        bool didMf = SUCCEEDED(hrMf);

        if (didMf) {
            Microsoft::WRL::ComPtr<IMFAttributes> pAttr;
            Microsoft::WRL::ComPtr<IMFMediaSource> pSource;
            if (SUCCEEDED(MFCreateAttributes(&pAttr, 2))) {
                pAttr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
                std::wstring wLink = SecondaryCameraCapture::utf8ToWide(worker->sourceId);
                pAttr->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wLink.c_str());
                MFCreateDeviceSource(pAttr.Get(), &pSource);
            }

            Microsoft::WRL::ComPtr<IMFAttributes> pReaderAttr;
            Microsoft::WRL::ComPtr<IMFSourceReader> pReader;
            if (pSource && SUCCEEDED(MFCreateAttributes(&pReaderAttr, 1))) {
                pReaderAttr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
                MFCreateSourceReaderFromMediaSource(pSource.Get(), pReaderAttr.Get(), &pReader);
            }

            if (pReader) {
                Microsoft::WRL::ComPtr<IMFMediaType> pOutType;
                if (SUCCEEDED(MFCreateMediaType(&pOutType))) {
                    pOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                    pOutType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                    pReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, pOutType.Get());
                }

                UINT32 camW = 640, camH = 360;
                Microsoft::WRL::ComPtr<IMFMediaType> pCurType;
                if (SUCCEEDED(pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pCurType))) {
                    MFGetAttributeSize(pCurType.Get(), MF_MT_FRAME_SIZE, &camW, &camH);
                }
                camW &= ~1u;
                camH &= ~1u;

                std::vector<uint8_t> tightNv12;
                while (worker->running.load()) {
                    DWORD streamIdx = 0, flags = 0;
                    LONGLONG ts = 0;
                    Microsoft::WRL::ComPtr<IMFSample> pSample;
                    HRESULT hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &pSample);
                    if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
                    if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                        Microsoft::WRL::ComPtr<IMFMediaType> pNewType;
                        if (SUCCEEDED(pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pNewType))) {
                            MFGetAttributeSize(pNewType.Get(), MF_MT_FRAME_SIZE, &camW, &camH);
                            camW &= ~1u;
                            camH &= ~1u;
                        }
                    }
                    if (!pSample || camW < 16 || camH < 16) continue;

                    Microsoft::WRL::ComPtr<IMFMediaBuffer> pBuf;
                    if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuf)) && pBuf) {
                        const size_t ySize = static_cast<size_t>(camW) * camH;
                        const size_t needed = ySize + ySize / 2;

                        bool handled2D = false;
                        Microsoft::WRL::ComPtr<IMF2DBuffer> pBuf2D;
                        if (SUCCEEDED(pBuf.As(&pBuf2D)) && pBuf2D) {
                            BYTE* pScanline0 = nullptr;
                            LONG pitch = 0;
                            if (SUCCEEDED(pBuf2D->Lock2D(&pScanline0, &pitch)) && pScanline0) {
                                // Для NV12 stride положительный (top-down); отрицательный pitch отправляем в безопасный fallback
                                if (pitch == static_cast<LONG>(camW)) {
                                    FrameOverlayPipCompositor::instance().updateLayerNv12Frame(
                                        worker->id, pScanline0, static_cast<int>(camW), static_cast<int>(camH));
                                    handled2D = true;
                                } else if (pitch > static_cast<LONG>(camW)) {
                                    tightNv12.resize(needed);
                                    for (UINT32 y = 0; y < camH; ++y) {
                                        memcpy(tightNv12.data() + static_cast<size_t>(y) * camW,
                                               pScanline0 + static_cast<size_t>(y) * static_cast<size_t>(pitch), camW);
                                    }
                                    const BYTE* srcUV = pScanline0 + static_cast<size_t>(camH) * static_cast<size_t>(pitch);
                                    uint8_t* dstUV = tightNv12.data() + ySize;
                                    for (UINT32 y = 0; y < camH / 2; ++y) {
                                        memcpy(dstUV + static_cast<size_t>(y) * camW,
                                               srcUV + static_cast<size_t>(y) * static_cast<size_t>(pitch), camW);
                                    }
                                    FrameOverlayPipCompositor::instance().updateLayerNv12Frame(
                                        worker->id, tightNv12.data(), static_cast<int>(camW), static_cast<int>(camH));
                                    handled2D = true;
                                }
                                pBuf2D->Unlock2D();
                            }
                        }
                        if (!handled2D) {
                            BYTE* pData = nullptr;
                            DWORD curLen = 0;
                            if (SUCCEEDED(pBuf->Lock(&pData, nullptr, &curLen)) && pData) {
                                if (curLen >= needed) {
                                    FrameOverlayPipCompositor::instance().updateLayerNv12Frame(
                                        worker->id, pData, static_cast<int>(camW), static_cast<int>(camH));
                                }
                                pBuf->Unlock();
                            }
                        }
                    }
                }
            } else {
                FrameOverlayPipCompositor::instance().setLayerStatus(worker->id, "offline");
            }
            if (pSource) pSource->Shutdown();
            MFShutdown();
        }
        if (didCo) CoUninitialize();
        worker->finished.store(true);
    }

    void phoneCameraLoop(std::shared_ptr<Worker> worker) {
        NvdecDecoder decoder;
        decoder.init(1280, 720);

        std::vector<uint8_t> naluBuf;
        std::vector<uint8_t> nv12Buf;

        while (worker->running.load()) {
            FrameOverlayPipCompositor::instance().setLayerStatus(worker->id, "connecting");

            PhoneConnectHook hook;
            {
                std::lock_guard<std::mutex> lock(m_mtx);
                hook = m_phoneConnectHook;
            }
            std::string authToken;
            if (hook) {
                auto res = hook(worker->sourceId, worker->name);
                if (!res.first) {
                    FrameOverlayPipCompositor::instance().setLayerStatus(worker->id, "offline");
                    for (int i = 0; i < 20 && worker->running.load(); ++i) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                    continue;
                }
                authToken = res.second;
            }

            if (!worker->running.load()) break;
            if (!worker->receiver->connectToPhone(worker->sourceId, 8554, authToken, true)) {
                FrameOverlayPipCompositor::instance().setLayerStatus(worker->id, "offline");
                for (int i = 0; i < 15 && worker->running.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                continue;
            }

            int lastOrient = -1;
            while (worker->running.load() && worker->receiver->isConnected()) {
                int64_t ptsUs = 0;
                bool isKey = false, isConfig = false, isHevc = true;
                int sz = worker->receiver->receiveNalu(naluBuf, &ptsUs, &isKey, &isConfig, &isHevc);
                if (sz == 0) continue; // нормальный idle-таймаут (например при смене линзы) — не рвём TCP
                if (sz < 0) break;

                // Автоматическая ориентация дополнительного телефона по его датчику (PKT_STATUS orient)
                int curOrient = worker->receiver->getLocalOrientation();
                if (curOrient >= 0 && curOrient != lastOrient) {
                    lastOrient = curOrient;
                    FrameOverlayPipCompositor::instance().setLayerAutoOrientation(worker->id, curOrient);
                }

                if (isConfig) {
                    bool cfgHevc = isConfigHevc(naluBuf.data(), static_cast<size_t>(sz));
                    AVCodecID targetCodec = cfgHevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
                    if (decoder.getCodecId() != targetCodec) {
                        decoder.setCodecId(targetCodec);
                    }
                    decoder.onVideoConfig(naluBuf.data(), sz);
                }

                decoder.decodeNaluDirect(naluBuf.data(), sz, [&](const AVFrame* f, int, int) {
                    int outW = 0, outH = 0;
                    if (avFrameToNv12(f, nv12Buf, outW, outH)) {
                        FrameOverlayPipCompositor::instance().updateLayerNv12Frame(
                            worker->id, nv12Buf.data(), outW, outH);
                    }
                });
            }

            worker->receiver->stop();
            decoder.flush();
            if (worker->running.load()) {
                FrameOverlayPipCompositor::instance().setLayerStatus(worker->id, "connecting");
                for (int i = 0; i < 10 && worker->running.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        }
        decoder.cleanup();
        worker->finished.store(true);
    }

    std::atomic<uint64_t> m_nextSeq{ 1 };
    std::mutex m_mtx;
    std::unordered_map<std::string, std::shared_ptr<Worker>> m_workers;
    std::mutex m_retireMtx;
    std::vector<std::shared_ptr<Worker>> m_retiredWorkers;
    PhoneConnectHook m_phoneConnectHook;
};
