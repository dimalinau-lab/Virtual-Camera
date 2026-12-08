#pragma once

#include <windows.h>
#include <onnxruntime_c_api.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>
#include "app_state.hpp"

/**
 * Настоящее нейросетевое размытие фона по контуру человека (ONNX Runtime + MediaPipe Selfie Segmentation):
 * - Динамически загружает `onnxruntime.dll` и `models/selfie_segmenter.onnx` рядом с VirtualCam.exe (без жёсткой линковки).
 * - Автоматически определяет активную область видео (игнорирует чёрные полосы 9:16 внутри 16:9).
 * - Вырезает контур человека (голова, волосы, очки, плечи, руки) с пиксельной точностью нейросети.
 * - Размывает обе плоскости NV12 (Y и UV) строго внутри активной области с мягким сглаживанием краёв.
 */
class GpuBackgroundBlur {
public:
    static GpuBackgroundBlur& instance() {
        static GpuBackgroundBlur inst;
        return inst;
    }

    void initRuntimeProbe() {
        std::lock_guard<std::mutex> lock(m_mtx);
        if (m_probed) return;
        m_probed = true;

        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return;
        std::filesystem::path appDir = std::filesystem::path(exePath).parent_path();
        std::error_code ec;
        std::filesystem::path ortDll = appDir / L"onnxruntime.dll";
        std::filesystem::path modelPath = appDir / L"models" / L"selfie_segmenter.onnx";
        if (!std::filesystem::exists(ortDll, ec) || !std::filesystem::exists(modelPath, ec)) {
            return;
        }

        HMODULE hOrt = LoadLibraryExW(ortDll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!hOrt) return;

        using GetApiBaseFn = const OrtApiBase* (ORT_API_CALL*)();
        auto fnGetApiBase = reinterpret_cast<GetApiBaseFn>(GetProcAddress(hOrt, "OrtGetApiBase"));
        if (!fnGetApiBase) {
            FreeLibrary(hOrt);
            return;
        }
        const OrtApiBase* apiBase = fnGetApiBase();
        const OrtApi* api = apiBase ? apiBase->GetApi(ORT_API_VERSION) : nullptr;
        if (!api) {
            FreeLibrary(hOrt);
            return;
        }

        OrtEnv* env = nullptr;
        OrtStatus* st = api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "VirtualCamSeg", &env);
        if (st || !env) {
            if (st) api->ReleaseStatus(st);
            FreeLibrary(hOrt);
            return;
        }

        OrtSessionOptions* opts = nullptr;
        st = api->CreateSessionOptions(&opts);
        if (st || !opts) {
            if (st) api->ReleaseStatus(st);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }
        api->SetIntraOpNumThreads(opts, 4);
        api->SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL);

        OrtSession* session = nullptr;
        st = api->CreateSession(env, modelPath.c_str(), opts, &session);
        api->ReleaseSessionOptions(opts);
        if (st || !session) {
            if (st) api->ReleaseStatus(st);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }

        OrtAllocator* allocator = nullptr;
        st = api->GetAllocatorWithDefaultOptions(&allocator);
        if (st || !allocator) {
            if (st) api->ReleaseStatus(st);
            api->ReleaseSession(session);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }

        char* inName = nullptr;
        char* outName = nullptr;
        st = api->SessionGetInputName(session, 0, allocator, &inName);
        if (st || !inName) {
            if (st) api->ReleaseStatus(st);
            api->ReleaseSession(session);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }
        st = api->SessionGetOutputName(session, 0, allocator, &outName);
        if (st || !outName) {
            if (st) api->ReleaseStatus(st);
            allocator->Free(allocator, inName);
            api->ReleaseSession(session);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }
        m_inputName = inName;
        m_outputName = outName;
        allocator->Free(allocator, inName);
        allocator->Free(allocator, outName);

        // Определяем форму входа (NCHW [1,3,H,W] или NHWC [1,H,W,3])
        OrtTypeInfo* inTypeInfo = nullptr;
        if (!api->SessionGetInputTypeInfo(session, 0, &inTypeInfo) && inTypeInfo) {
            const OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;
            if (!api->CastTypeInfoToTensorInfo(inTypeInfo, &shapeInfo) && shapeInfo) {
                size_t numDims = 0;
                if (!api->GetDimensionsCount(shapeInfo, &numDims) && numDims == 4) {
                    int64_t dims[4] = {};
                    if (!api->GetDimensions(shapeInfo, dims, 4)) {
                        if (dims[1] == 3) {
                            m_isNchw = true;
                            m_modelH = (dims[2] > 0) ? static_cast<int>(dims[2]) : 256;
                            m_modelW = (dims[3] > 0) ? static_cast<int>(dims[3]) : 256;
                        } else if (dims[3] == 3) {
                            m_isNchw = false;
                            m_modelH = (dims[1] > 0) ? static_cast<int>(dims[1]) : 256;
                            m_modelW = (dims[2] > 0) ? static_cast<int>(dims[2]) : 256;
                        }
                    }
                }
            }
            api->ReleaseTypeInfo(inTypeInfo);
        }

        OrtMemoryInfo* memInfo = nullptr;
        st = api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memInfo);
        if (st || !memInfo) {
            if (st) api->ReleaseStatus(st);
            api->ReleaseSession(session);
            api->ReleaseEnv(env);
            FreeLibrary(hOrt);
            return;
        }

        m_ortModule = hOrt;
        m_ortApi = api;
        m_ortEnv = env;
        m_ortSession = session;
        m_ortMemInfo = memInfo;
        m_inputTensorBuf.resize(static_cast<size_t>(3) * m_modelW * m_modelH);
        m_onnxAvailable.store(true);
    }

    bool isOnnxAvailable() const { return m_onnxAvailable.load(std::memory_order_relaxed); }

    void setEnabled(bool enabled) { m_enabled.store(enabled, std::memory_order_relaxed); }
    bool isEnabled() const { return m_enabled.load(std::memory_order_relaxed); }

    void setStrength(int strength) {
        m_strength.store((std::clamp)(strength, 1, 10), std::memory_order_relaxed);
    }
    int getStrength() const { return m_strength.load(std::memory_order_relaxed); }

    void applyNv12(uint8_t* nv12, int width, int height) {
        if (!m_enabled.load(std::memory_order_relaxed) || !nv12 || width < 64 || height < 64) return;
        initRuntimeProbe();

        std::lock_guard<std::mutex> lock(m_mtx);
        if (!m_onnxAvailable.load(std::memory_order_relaxed) || !m_ortSession) return;

        // 1. Определяем активную область видео (исключаем чёрные боковые полосы при 9:16 внутри 16:9)
        int roiX0 = 0, roiX1 = width;
        if (g_isStreamActive.load(std::memory_order_relaxed)) {
            const int curOrient = g_streamOrientation.load(std::memory_order_relaxed);
            const int curAspect = g_aspectRatioMode.load(std::memory_order_relaxed);
            float halfW = 0.5f;
            if (curOrient == 90 || curOrient == 270) {
                if (curAspect == 1) halfW = 0.375f;
                else if (curAspect == 2) halfW = 0.5f;
                else halfW = 0.1582f;
            } else {
                halfW = (curAspect == 1) ? 0.375f : 0.5f;
            }
            roiX0 = (std::clamp)(static_cast<int>((0.5f - halfW) * static_cast<float>(width)) & ~1, 0, width - 32);
            roiX1 = (std::clamp)(static_cast<int>((0.5f + halfW) * static_cast<float>(width)) & ~1, roiX0 + 32, width);
        } else {
            detectActiveHorizontalBounds(nv12, width, height, roiX0, roiX1);
        }
        const int roiW = roiX1 - roiX0;
        if (roiW < 64) return;

        uint8_t* uvPlane = nv12 + static_cast<size_t>(width) * height;
        const int halfH = height / 2;

        // 2. Запускаем нейросеть сегментации (каждый 2-й кадр для экономии CPU, с плавным EMA-сглаживанием)
        const bool needInfer = (m_maskW != m_modelW || m_maskH != m_modelH || m_maskAlpha.empty() || ((m_frameCounter++ & 1u) == 0));
        if (needInfer) {
            runOnnxSegmentationLocked(nv12, uvPlane, width, height, roiX0, roiW);
        }
        if (m_maskAlpha.empty() || m_maskW <= 0 || m_maskH <= 0) return;

        // 3. Размываем активную область [roiX0..roiX1] на 1/4 разрешении (и Y, и UV!)
        const int dsW = (std::max)(16, roiW / 4);
        const int dsH = (std::max)(16, height / 4);
        const size_t dsCount = static_cast<size_t>(dsW) * dsH;
        if (m_dsY.size() < dsCount) {
            m_dsY.resize(dsCount);
            m_dsU.resize(dsCount);
            m_dsV.resize(dsCount);
            m_tmpY.resize(dsCount);
            m_tmpU.resize(dsCount);
            m_tmpV.resize(dsCount);
            m_blurY.resize(dsCount);
            m_blurU.resize(dsCount);
            m_blurV.resize(dsCount);
        }

        for (int y = 0; y < dsH; ++y) {
            const int sy = (y * height) / dsH;
            const uint8_t* srcY = nv12 + static_cast<size_t>(sy) * width;
            const uint8_t* srcUV = uvPlane + static_cast<size_t>((std::min)(sy >> 1, halfH - 1)) * width;
            const size_t dstOff = static_cast<size_t>(y) * dsW;
            for (int x = 0; x < dsW; ++x) {
                const int sx = roiX0 + (x * roiW) / dsW;
                const int sxEven = sx & ~1;
                m_dsY[dstOff + x] = srcY[sx];
                m_dsU[dstOff + x] = srcUV[sxEven];
                m_dsV[dstOff + x] = srcUV[sxEven + 1];
            }
        }

        const int r = (std::clamp)(m_strength.load(std::memory_order_relaxed) + 2, 2, 14);
        // Двойной box-blur даёт мягкое гауссоподобное оптическое боке
        boxBlurPlane(m_dsY.data(), m_tmpY.data(), m_blurY.data(), dsW, dsH, r);
        boxBlurPlane(m_blurY.data(), m_tmpY.data(), m_blurY.data(), dsW, dsH, (std::max)(1, r / 2));
        boxBlurPlane(m_dsU.data(), m_tmpU.data(), m_blurU.data(), dsW, dsH, r);
        boxBlurPlane(m_dsV.data(), m_tmpV.data(), m_blurV.data(), dsW, dsH, r);

        // 4. Композитинг Y-плоскости строго внутри активной области [roiX0..roiX1] по маске нейросети
        for (int y = 0; y < height; ++y) {
            const int my = (y * m_maskH) / height;
            const int by = (y * dsH) / height;
            const uint8_t* maskRow = m_maskAlpha.data() + static_cast<size_t>(my) * m_maskW;
            const uint8_t* blurRow = m_blurY.data() + static_cast<size_t>(by) * dsW;
            uint8_t* rowY = nv12 + static_cast<size_t>(y) * width;

            for (int x = roiX0; x < roiX1; ++x) {
                const int rx = x - roiX0;
                const int mx = (rx * m_maskW) / roiW;
                const uint8_t bgAlpha = maskRow[mx]; // 0 = человек (резко), 255 = фон (размыто)
                if (bgAlpha == 0) continue;
                const int bx = (rx * dsW) / roiW;
                const uint8_t bY = blurRow[bx];
                if (bgAlpha == 255) {
                    rowY[x] = bY;
                } else {
                    const int orig = rowY[x];
                    rowY[x] = static_cast<uint8_t>(orig + ((static_cast<int>(bY) - orig) * bgAlpha) / 255);
                }
            }
        }

        // 5. Композитинг UV-плоскости строго внутри [roiX0..roiX1]
        const int roiX0Even = (roiX0 + 1) & ~1;
        const int roiX1Even = roiX1 & ~1;
        for (int y = 0; y < halfH; ++y) {
            const int my = (y * m_maskH) / halfH;
            const int by = (y * dsH) / halfH;
            const uint8_t* maskRow = m_maskAlpha.data() + static_cast<size_t>(my) * m_maskW;
            const uint8_t* bURow = m_blurU.data() + static_cast<size_t>(by) * dsW;
            const uint8_t* bVRow = m_blurV.data() + static_cast<size_t>(by) * dsW;
            uint8_t* rowUV = uvPlane + static_cast<size_t>(y) * width;

            for (int x = roiX0Even; x < roiX1Even; x += 2) {
                const int rx = x - roiX0;
                const int mx = (rx * m_maskW) / roiW;
                const uint8_t bgAlpha = maskRow[mx];
                if (bgAlpha == 0) continue;
                const int bx = (rx * dsW) / roiW;
                if (bgAlpha == 255) {
                    rowUV[x] = bURow[bx];
                    rowUV[x + 1] = bVRow[bx];
                } else {
                    rowUV[x]     = static_cast<uint8_t>(rowUV[x]     + ((static_cast<int>(bURow[bx]) - rowUV[x])     * bgAlpha) / 255);
                    rowUV[x + 1] = static_cast<uint8_t>(rowUV[x + 1] + ((static_cast<int>(bVRow[bx]) - rowUV[x + 1]) * bgAlpha) / 255);
                }
            }
        }
    }

    void shutdown() {
        std::lock_guard<std::mutex> lock(m_mtx);
        m_onnxAvailable.store(false, std::memory_order_relaxed);
        if (m_ortApi) {
            if (m_ortMemInfo) { m_ortApi->ReleaseMemoryInfo(m_ortMemInfo); m_ortMemInfo = nullptr; }
            if (m_ortSession) { m_ortApi->ReleaseSession(m_ortSession); m_ortSession = nullptr; }
            if (m_ortEnv) { m_ortApi->ReleaseEnv(m_ortEnv); m_ortEnv = nullptr; }
            m_ortApi = nullptr;
        }
        if (m_ortModule) {
            FreeLibrary(m_ortModule);
            m_ortModule = nullptr;
        }
    }

private:
    GpuBackgroundBlur() = default;
    ~GpuBackgroundBlur() {
        // Очистка ONNX Runtime выполняется явно в shutdown() до завершения main(),
        // чтобы избежать deadlock под Windows Loader Lock в статическом atexit-деструкторе.
    }

    static void detectActiveHorizontalBounds(const uint8_t* nv12, int w, int h, int& outX0, int& outX1) {
        outX0 = 0;
        outX1 = w;
        const int sampleRows[5] = { h / 6, h / 3, h / 2, (h * 2) / 3, (h * 5) / 6 };
        auto colIsBlack = [&](int x) -> bool {
            for (int r : sampleRows) {
                if (nv12[static_cast<size_t>(r) * w + x] > 22) return false;
            }
            return true;
        };
        int left = 0;
        while (left < w / 2 && colIsBlack(left)) left += 2;
        int right = w - 1;
        while (right > w / 2 && colIsBlack(right)) right -= 2;

        if (left > 24 && (w - 1 - right) > 24 && (right - left) >= w / 4) {
            outX0 = (left + 2) & ~1;
            outX1 = right & ~1;
        }
    }

    void runOnnxSegmentationLocked(const uint8_t* nv12, const uint8_t* uvPlane, int w, int h, int roiX0, int roiW) {
        const int mw = m_modelW;
        const int mh = m_modelH;
        const int halfH = h / 2;
        const size_t planeSz = static_cast<size_t>(mw) * mh;

        // Конвертация активной области NV12 -> RGB float32 [0..1]
        for (int y = 0; y < mh; ++y) {
            const int sy = (y * h) / mh;
            const uint8_t* yRow = nv12 + static_cast<size_t>(sy) * w;
            const uint8_t* uvRow = uvPlane + static_cast<size_t>((std::min)(sy >> 1, halfH - 1)) * w;
            for (int x = 0; x < mw; ++x) {
                const int sx = roiX0 + (x * roiW) / mw;
                const int sxEven = sx & ~1;
                const float Y = static_cast<float>(yRow[sx]);
                const float U = static_cast<float>(uvRow[sxEven]) - 128.0f;
                const float V = static_cast<float>(uvRow[sxEven + 1]) - 128.0f;

                const float rf = (std::clamp)((Y + 1.402f * V) / 255.0f, 0.0f, 1.0f);
                const float gf = (std::clamp)((Y - 0.344136f * U - 0.714136f * V) / 255.0f, 0.0f, 1.0f);
                const float bf = (std::clamp)((Y + 1.772f * U) / 255.0f, 0.0f, 1.0f);

                const size_t idx = static_cast<size_t>(y) * mw + x;
                if (m_isNchw) {
                    m_inputTensorBuf[idx] = rf;
                    m_inputTensorBuf[planeSz + idx] = gf;
                    m_inputTensorBuf[planeSz * 2 + idx] = bf;
                } else {
                    m_inputTensorBuf[idx * 3 + 0] = rf;
                    m_inputTensorBuf[idx * 3 + 1] = gf;
                    m_inputTensorBuf[idx * 3 + 2] = bf;
                }
            }
        }

        const int64_t inShape[4] = { 1, m_isNchw ? 3 : mh, m_isNchw ? mh : mw, m_isNchw ? mw : 3 };
        OrtValue* inTensor = nullptr;
        OrtStatus* st = m_ortApi->CreateTensorWithDataAsOrtValue(
            m_ortMemInfo,
            m_inputTensorBuf.data(),
            m_inputTensorBuf.size() * sizeof(float),
            inShape, 4,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
            &inTensor
        );
        if (st || !inTensor) {
            if (st) m_ortApi->ReleaseStatus(st);
            return;
        }

        const char* inputNames[1] = { m_inputName.c_str() };
        const char* outputNames[1] = { m_outputName.c_str() };
        OrtValue* outTensor = nullptr;
        st = m_ortApi->Run(m_ortSession, nullptr, inputNames, &inTensor, 1, outputNames, 1, &outTensor);
        m_ortApi->ReleaseValue(inTensor);
        if (st || !outTensor) {
            if (st) m_ortApi->ReleaseStatus(st);
            return;
        }

        OrtTensorTypeAndShapeInfo* outShapeInfo = nullptr;
        float* outData = nullptr;
        if (!m_ortApi->GetTensorTypeAndShape(outTensor, &outShapeInfo) && outShapeInfo &&
            !m_ortApi->GetTensorMutableData(outTensor, reinterpret_cast<void**>(&outData)) && outData) {
            size_t numDims = 0;
            m_ortApi->GetDimensionsCount(outShapeInfo, &numDims);
            std::vector<int64_t> dims(numDims, 1);
            if (numDims > 0) m_ortApi->GetDimensions(outShapeInfo, dims.data(), numDims);

            int omW = mw, omH = mh, channels = 1;
            bool outNchw = true;
            if (numDims == 4) {
                if (dims[1] <= 2 && dims[2] >= 64 && dims[3] >= 64) {
                    channels = static_cast<int>(dims[1]);
                    omH = static_cast<int>(dims[2]);
                    omW = static_cast<int>(dims[3]);
                    outNchw = true;
                } else if (dims[3] <= 2 && dims[1] >= 64 && dims[2] >= 64) {
                    omH = static_cast<int>(dims[1]);
                    omW = static_cast<int>(dims[2]);
                    channels = static_cast<int>(dims[3]);
                    outNchw = false;
                }
            } else if (numDims == 3) {
                omH = static_cast<int>(dims[1]);
                omW = static_cast<int>(dims[2]);
            }

            const size_t maskCount = static_cast<size_t>(omW) * omH;
            if (m_maskRaw.size() != maskCount) {
                m_maskRaw.resize(maskCount);
                m_maskTmp.resize(maskCount);
                m_maskAlpha.resize(maskCount);
                m_maskPrev.assign(maskCount, 0);
            }
            m_maskW = omW;
            m_maskH = omH;

            // Проверяем, логиты ли это (значения < 0 или > 1)
            bool isLogit = false;
            for (size_t i = 0; i < (std::min)(maskCount, static_cast<size_t>(256)); i += 8) {
                float v = outData[i];
                if (v < -0.05f || v > 1.05f) { isLogit = true; break; }
            }

            for (size_t i = 0; i < maskCount; ++i) {
                float personProb = 0.0f;
                if (channels == 2) {
                    float vBg = outNchw ? outData[i] : outData[i * 2];
                    float vFg = outNchw ? outData[maskCount + i] : outData[i * 2 + 1];
                    if (isLogit) {
                        float m = (std::max)(vBg, vFg);
                        float eBg = std::exp(vBg - m);
                        float eFg = std::exp(vFg - m);
                        personProb = eFg / (eBg + eFg);
                    } else {
                        personProb = (std::clamp)(vFg, 0.0f, 1.0f);
                    }
                } else {
                    float v = outData[i];
                    personProb = isLogit ? (1.0f / (1.0f + std::exp(-v))) : (std::clamp)(v, 0.0f, 1.0f);
                }

                // Мягкий порог (smoothstep): < 0.35 -> фон (255), > 0.65 -> человек (0)
                float bgProb = (std::clamp)((0.65f - personProb) / 0.30f, 0.0f, 1.0f);
                uint8_t target = static_cast<uint8_t>(bgProb * 255.0f);
                // Временное сглаживание (EMA) убирает дрожание контура волос
                uint8_t ema = static_cast<uint8_t>((static_cast<int>(m_maskPrev[i]) * 2 + target * 6) >> 3);
                m_maskPrev[i] = ema;
                m_maskRaw[i] = ema;
            }

            // Лёгкое сглаживание краёв маски (feathering 1px)
            boxBlurPlane(m_maskRaw.data(), m_maskTmp.data(), m_maskAlpha.data(), omW, omH, 1);
            m_ortApi->ReleaseTensorTypeAndShapeInfo(outShapeInfo);
        }
        m_ortApi->ReleaseValue(outTensor);
    }

    static void boxBlurPlane(const uint8_t* src, uint8_t* tmp, uint8_t* dst, int w, int h, int r) {
        const int win = r * 2 + 1;
        for (int y = 0; y < h; ++y) {
            const uint8_t* sRow = src + static_cast<size_t>(y) * w;
            uint8_t* tRow = tmp + static_cast<size_t>(y) * w;
            int acc = 0;
            for (int k = -r; k <= r; ++k) acc += sRow[(std::clamp)(k, 0, w - 1)];
            for (int x = 0; x < w; ++x) {
                tRow[x] = static_cast<uint8_t>(acc / win);
                acc += sRow[(std::clamp)(x + r + 1, 0, w - 1)] - sRow[(std::clamp)(x - r, 0, w - 1)];
            }
        }
        for (int x = 0; x < w; ++x) {
            int acc = 0;
            for (int k = -r; k <= r; ++k) acc += tmp[static_cast<size_t>((std::clamp)(k, 0, h - 1)) * w + x];
            for (int y = 0; y < h; ++y) {
                dst[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>(acc / win);
                acc += tmp[static_cast<size_t>((std::clamp)(y + r + 1, 0, h - 1)) * w + x]
                     - tmp[static_cast<size_t>((std::clamp)(y - r, 0, h - 1)) * w + x];
            }
        }
    }

    std::mutex m_mtx;
    bool m_probed = false;
    HMODULE m_ortModule = nullptr;
    const OrtApi* m_ortApi = nullptr;
    OrtEnv* m_ortEnv = nullptr;
    OrtSession* m_ortSession = nullptr;
    OrtMemoryInfo* m_ortMemInfo = nullptr;
    std::string m_inputName;
    std::string m_outputName;
    bool m_isNchw = true;
    int m_modelW = 256;
    int m_modelH = 256;
    uint32_t m_frameCounter = 0;

    std::atomic<bool> m_onnxAvailable{ false };
    std::atomic<bool> m_enabled{ false };
    std::atomic<int> m_strength{ 5 };

    std::vector<float> m_inputTensorBuf;
    int m_maskW = 0, m_maskH = 0;
    std::vector<uint8_t> m_maskRaw, m_maskTmp, m_maskAlpha, m_maskPrev;
    std::vector<uint8_t> m_dsY, m_dsU, m_dsV;
    std::vector<uint8_t> m_tmpY, m_tmpU, m_tmpV;
    std::vector<uint8_t> m_blurY, m_blurU, m_blurV;
};
