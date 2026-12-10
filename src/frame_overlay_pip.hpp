#pragma once

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "app_state.hpp"

struct MainTransformInfo {
    bool custom = false;
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;
    float actualX = 0.0f;
    float actualY = 0.0f;
    float actualW = 1.0f;
    float actualH = 1.0f;
};

struct OverlayCameraLayerInfo {
    std::string id;
    std::string sourceType; // "pc" or "phone"
    std::string sourceId;   // symbolic link or IPv4
    std::string name;
    bool visible = true;
    int corner = 0;         // 0=BR, 1=BL, 2=TR, 3=TL, 4=BC, 5=TC
    int scalePct = 28;      // 10..80
    int rotation = 0;       // 0, 90, 180, 270
    bool customPos = false;
    float posX = 0.0f;
    float posY = 0.0f;
    bool customSize = false;
    float customW = 0.28f;
    float customH = 0.28f;
    float rectX = 0.0f;     // нормализованные 0..1 координаты последнего отрендеренного прямоугольника
    float rectY = 0.0f;
    float rectW = 0.28f;
    float rectH = 0.28f;
    bool live = false;
    std::string status;     // "live", "connecting", "offline"
};

/**
 * Нулевая-задержка NV12 композитор оверлеев и дополнительных камер (неограниченное число слоёв):
 * 1. Акцентная рамка вебки (Border)
 * 2. Экран «Скоро вернусь» (полная чёрная заглушка)
 * 3. Текстовый водяной знак / плашка (GDI-кэшированный альфа-бленд, < 0.15 мс)
 * 4. Дополнительные камеры (телефоны по Wi-Fi и веб-камеры ПК — любое количество слоёв)
 */
class FrameOverlayPipCompositor {
public:
    static FrameOverlayPipCompositor& instance() {
        static FrameOverlayPipCompositor inst;
        return inst;
    }

    // --- Оверлеи ---
    void setBorderEnabled(bool en) { m_borderEnabled.store(en, std::memory_order_relaxed); }
    bool isBorderEnabled() const { return m_borderEnabled.load(std::memory_order_relaxed); }

    void setBrbMode(bool en) { m_brbMode.store(en, std::memory_order_relaxed); }
    bool isBrbMode() const { return m_brbMode.load(std::memory_order_relaxed); }

    void setWatermarkText(const std::string& text) {
        std::lock_guard<std::mutex> lock(m_mtx);
        if (m_watermarkText == text) return;
        m_watermarkText = text.substr(0, 64);
        m_watermarkDirty = true;
    }

    std::string getWatermarkText() {
        std::lock_guard<std::mutex> lock(m_mtx);
        return m_watermarkText;
    }

    struct WatermarkTransform {
        std::string text;
        bool custom = false;
        float x = 0.0f;
        float y = 0.0f;
        float scale = 1.0f;
        float actualX = 0.0f;
        float actualY = 0.0f;
        float actualW = 0.0f;
        float actualH = 0.0f;
    };

    void setWatermarkTransform(bool custom, float x, float y, float scale) {
        std::lock_guard<std::mutex> lock(m_mtx);
        if (!custom) {
            m_wmCustom = false;
            m_wmX = 0.0f;
            m_wmY = 0.0f;
            m_wmScale = 1.0f;
            if (m_wmRenderedFontPx != 22) {
                m_watermarkDirty = true;
            }
            return;
        }
        m_wmCustom = true;
        m_wmX = (std::clamp)(x, 0.0f, 0.98f);
        m_wmY = (std::clamp)(y, 0.0f, 0.98f);
        const float nextScale = (std::clamp)(scale, 0.5f, 3.0f);
        if (std::fabs(nextScale - m_wmScale) > 0.005f) {
            m_wmScale = nextScale;
            m_watermarkDirty = true;
        }
    }

    WatermarkTransform getWatermarkTransform() {
        std::lock_guard<std::mutex> lock(m_mtx);
        WatermarkTransform out;
        out.text = m_watermarkText;
        out.custom = m_wmCustom;
        out.x = m_wmX;
        out.y = m_wmY;
        out.scale = m_wmScale;
        if (!m_watermarkText.empty()) {
            if (m_watermarkDirty || m_wmAlpha.empty()) {
                rebuildWatermarkAlphaLocked();
            }
            if (m_wmW > 0 && m_wmH > 0) {
                int dstX = 0, dstY = 0;
                computeWatermarkRectLocked(m_lastFrameW, m_lastFrameH, dstX, dstY);
                out.actualX = m_wmActualX;
                out.actualY = m_wmActualY;
                out.actualW = m_wmActualW;
                out.actualH = m_wmActualH;
            }
        }
        return out;
    }

    // --- Дополнительные камеры (многослойный композитинг) ---
    void addOrUpdateLayer(const std::string& id, const std::string& sourceType,
                          const std::string& sourceId, const std::string& name,
                          int corner = 0, int scalePct = 28, bool visible = true) {
        if (id.empty()) return;
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (auto& layer : m_layers) {
            if (layer.id == id) {
                layer.sourceType = sourceType;
                layer.sourceId = sourceId;
                if (!name.empty()) layer.name = name;
                layer.corner = (std::clamp)(corner, 0, 5);
                layer.scalePct = (std::clamp)(scalePct, 15, 50);
                layer.visible = visible;
                refreshHasVisibleLayersLocked();
                return;
            }
        }
        CameraLayer layer;
        layer.id = id;
        layer.sourceType = sourceType;
        layer.sourceId = sourceId;
        layer.name = name.empty() ? sourceId : name;
        layer.corner = (std::clamp)(corner, 0, 5);
        layer.scalePct = (std::clamp)(scalePct, 10, 80);
        layer.visible = visible;
        layer.status = "connecting";
        m_layers.push_back(std::move(layer));
        refreshHasVisibleLayersLocked();
    }

    bool updateLayerSettings(const std::string& id, int visibleOpt, int cornerOpt, int scaleOpt,
                             int rotationOpt = -1, float posXOpt = -1.0f, float posYOpt = -1.0f,
                             float widthOpt = -1.0f, float heightOpt = -1.0f) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (auto& layer : m_layers) {
            if (layer.id == id) {
                if (visibleOpt >= 0) layer.visible = (visibleOpt != 0);
                if (cornerOpt >= 0) {
                    layer.corner = (std::clamp)(cornerOpt, 0, 5);
                    layer.customPos = false; // выбор пресета угла сбрасывает ручную позицию
                }
                if (scaleOpt >= 0) {
                    layer.scalePct = (std::clamp)(scaleOpt, 10, 80);
                    layer.customSize = false; // слайдер масштаба возвращает пропорциональный размер
                }
                if (rotationOpt >= 0) layer.rotation = ((rotationOpt % 360) + 360) % 360;
                if (posXOpt >= 0.0f && posYOpt >= 0.0f) {
                    layer.customPos = true;
                    layer.posX = (std::clamp)(posXOpt, 0.0f, 1.0f);
                    layer.posY = (std::clamp)(posYOpt, 0.0f, 1.0f);
                    layer.lastRectX = layer.posX;
                    layer.lastRectY = layer.posY;
                }
                if (widthOpt > 0.0f && heightOpt > 0.0f) {
                    layer.customSize = true;
                    layer.customW = (std::clamp)(widthOpt, 0.05f, 1.0f);
                    layer.customH = (std::clamp)(heightOpt, 0.05f, 1.0f);
                    layer.lastRectW = layer.customW;
                    layer.lastRectH = layer.customH;
                }
                refreshHasVisibleLayersLocked();
                return true;
            }
        }
        return false;
    }

    bool hasActiveLayers() const {
        return m_hasVisibleLayers.load(std::memory_order_relaxed);
    }

    // --- Свободное положение и размер основного видеопотока ---
    void setMainTransform(bool custom, float x, float y, float w, float h) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        m_mainCustom = custom;
        if (custom) {
            m_mainX = (std::clamp)(x, 0.0f, 0.95f);
            m_mainY = (std::clamp)(y, 0.0f, 0.95f);
            m_mainW = (std::clamp)(w, 0.06f, 1.0f);
            m_mainH = (std::clamp)(h, 0.06f, 1.0f);
        } else {
            m_mainX = 0.0f;
            m_mainY = 0.0f;
            m_mainW = 1.0f;
            m_mainH = 1.0f;
        }
        m_hasMainTransform.store(custom, std::memory_order_relaxed);
    }

    bool hasMainTransform() const {
        return m_hasMainTransform.load(std::memory_order_relaxed);
    }

    static void computeDeterministicMainStrip(int width, int& outX0, int& outX1) {
        const int curOrient = g_streamOrientation.load(std::memory_order_relaxed);
        const int curAspect = g_aspectRatioMode.load(std::memory_order_relaxed);
        float halfW = 0.5f;
        if (curOrient == 90 || curOrient == 270) {
            if (curAspect == 1) halfW = 0.375f;
            else if (curAspect == 2) halfW = 0.5f;
            else halfW = 0.1582f; // точная ширина 9:16 внутри 16:9
        } else {
            halfW = (curAspect == 1) ? 0.375f : 0.5f;
        }
        outX0 = (std::clamp)(static_cast<int>((0.5f - halfW) * static_cast<float>(width)) & ~1, 0, width - 32);
        outX1 = (std::clamp)(static_cast<int>((0.5f + halfW) * static_cast<float>(width)) & ~1, outX0 + 32, width);
    }

    MainTransformInfo getMainTransform() {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        MainTransformInfo info;
        info.custom = m_mainCustom;
        info.x = m_mainX;
        info.y = m_mainY;
        info.w = m_mainW;
        info.h = m_mainH;
        if (m_mainCustom) {
            info.actualX = m_mainX;
            info.actualY = m_mainY;
            info.actualW = m_mainW;
            info.actualH = m_mainH;
        } else if (g_isStreamActive.load(std::memory_order_relaxed)) {
            int sx0 = 0, sx1 = 10000;
            computeDeterministicMainStrip(10000, sx0, sx1);
            info.actualX = static_cast<float>(sx0) / 10000.0f;
            info.actualY = 0.0f;
            info.actualW = static_cast<float>(sx1 - sx0) / 10000.0f;
            info.actualH = 1.0f;
        } else {
            info.actualX = m_lastMainActiveX;
            info.actualY = 0.0f;
            info.actualW = m_lastMainActiveW;
            info.actualH = 1.0f;
        }
        return info;
    }

    void setLayerStatus(const std::string& id, const std::string& status) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (auto& layer : m_layers) {
            if (layer.id == id) {
                layer.status = status;
                return;
            }
        }
    }

    void setLayerAutoOrientation(const std::string& id, int orientDeg) {
        int norm = ((orientDeg % 360) + 360) % 360;
        if (norm != 0 && norm != 90 && norm != 180 && norm != 270) return;
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (auto& layer : m_layers) {
            if (layer.id == id) {
                layer.autoRotation = norm;
                return;
            }
        }
    }

    bool removeLayer(const std::string& id) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        auto it = std::remove_if(m_layers.begin(), m_layers.end(),
            [&](const CameraLayer& l) { return l.id == id; });
        if (it == m_layers.end()) return false;
        m_layers.erase(it, m_layers.end());
        refreshHasVisibleLayersLocked();
        return true;
    }

    // Изменение порядка слоёв (Z-order): delta > 0 — поднять выше (поверх), delta < 0 — опустить ниже
    bool moveLayerOrder(const std::string& id, int delta) {
        if (delta == 0) return false;
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (size_t i = 0; i < m_layers.size(); ++i) {
            if (m_layers[i].id == id) {
                if (delta > 0 && i + 1 < m_layers.size()) {
                    std::swap(m_layers[i], m_layers[i + 1]);
                    return true;
                }
                if (delta < 0 && i > 0) {
                    std::swap(m_layers[i], m_layers[i - 1]);
                    return true;
                }
                return false;
            }
        }
        return false;
    }

    void updateLayerNv12Frame(const std::string& id, const uint8_t* nv12, int w, int h) {
        if (id.empty() || !nv12 || w < 16 || h < 16 || (w & 1) || (h & 1)) return;
        const size_t bytes = static_cast<size_t>(w) * h * 3 / 2;
        std::lock_guard<std::mutex> lock(m_pipMtx);
        for (auto& layer : m_layers) {
            if (layer.id == id) {
                layer.nv12Buf.resize(bytes);
                memcpy(layer.nv12Buf.data(), nv12, bytes);
                layer.srcW = w;
                layer.srcH = h;
                layer.lastTick = GetTickCount64();
                layer.status = "live";
                return;
            }
        }
    }

    std::vector<OverlayCameraLayerInfo> getLayersSnapshot() {
        std::vector<OverlayCameraLayerInfo> out;
        const uint64_t now = GetTickCount64();
        std::lock_guard<std::mutex> lock(m_pipMtx);
        out.reserve(m_layers.size());
        for (const auto& l : m_layers) {
            OverlayCameraLayerInfo info;
            info.id = l.id;
            info.sourceType = l.sourceType;
            info.sourceId = l.sourceId;
            info.name = l.name;
            info.visible = l.visible;
            info.corner = l.corner;
            info.scalePct = l.scalePct;
            info.rotation = (l.autoRotation + l.rotation) % 360;
            info.customPos = l.customPos;
            info.posX = l.posX;
            info.posY = l.posY;
            info.customSize = l.customSize;
            info.customW = l.customW;
            info.customH = l.customH;
            info.rectX = l.lastRectX;
            info.rectY = l.lastRectY;
            info.rectW = l.lastRectW;
            info.rectH = l.lastRectH;
            info.live = (!l.nv12Buf.empty() && l.srcW >= 16 && l.srcH >= 16 && (now - l.lastTick <= 5000));
            info.status = info.live ? "live" : (l.status.empty() ? "connecting" : l.status);
            out.push_back(std::move(info));
        }
        return out;
    }

    // Legacy single-PiP compatibility wrappers
    void setPipEnabled(bool en) { m_pipEnabled.store(en, std::memory_order_relaxed); }
    bool isPipEnabled() const { return m_pipEnabled.load(std::memory_order_relaxed); }
    void setPipCorner(int corner) { m_pipCorner.store((std::clamp)(corner, 0, 5), std::memory_order_relaxed); }
    int getPipCorner() const { return m_pipCorner.load(std::memory_order_relaxed); }
    void setPipScalePercent(int pct) { m_pipScalePct.store((std::clamp)(pct, 15, 50), std::memory_order_relaxed); }
    int getPipScalePercent() const { return m_pipScalePct.load(std::memory_order_relaxed); }

    void updateSecondaryNv12Frame(const uint8_t* nv12, int w, int h) {
        if (!nv12 || w < 16 || h < 16 || (w & 1) || (h & 1)) return;
        const size_t bytes = static_cast<size_t>(w) * h * 3 / 2;
        std::lock_guard<std::mutex> lock(m_pipMtx);
        m_pipBuf.resize(bytes);
        memcpy(m_pipBuf.data(), nv12, bytes);
        m_pipSrcW = w;
        m_pipSrcH = h;
        m_pipLastTick = GetTickCount64();
    }

    // Главный проход композитинга прямо поверх NV12-кадра (in-place)
    void applyNv12(uint8_t* nv12, int width, int height, bool hasMainVideo = true) {
        if (!nv12 || width < 64 || height < 64) return;

        // 1. Режим «Скоро вернусь»: полная чёрная заглушка (100% скрывает камеру) + карточка в центре
        if (m_brbMode.load(std::memory_order_relaxed)) {
            const size_t yCount = static_cast<size_t>(width) * height;
            memset(nv12, 16, yCount);
            memset(nv12 + yCount, 128, yCount / 2);
            drawCenterCard(nv12, width, height, L"СКОРО ВЕРНУСЬ");
            return;
        }

        // 1.5. Свободное положение и размер основного видеопотока (пропускаем на пустом автономном холсте)
        if (hasMainVideo) {
            applyMainTransformNv12(nv12, width, height);
        }

        // 2. Дополнительные камеры (все активные видимые слои + legacy PiP)
        compositeAllLayersNv12(nv12, width, height);
        if (m_pipEnabled.load(std::memory_order_relaxed)) {
            compositePipNv12(nv12, width, height);
        }

        // 3. Водяной знак (текст в правом верхнем углу по умолчанию или свободная позиция/масштаб)
        {
            std::lock_guard<std::mutex> lock(m_mtx);
            m_lastFrameW = width;
            m_lastFrameH = height;
            if (!m_watermarkText.empty()) {
                if (m_watermarkDirty || m_wmAlpha.empty()) {
                    rebuildWatermarkAlphaLocked();
                }
                if (m_wmW > 0 && m_wmH > 0 && !m_wmAlpha.empty()) {
                    int dstX = 0, dstY = 0;
                    computeWatermarkRectLocked(width, height, dstX, dstY);
                    blendAlphaText(nv12, width, height, dstX, dstY, m_wmAlpha.data(), m_wmW, m_wmH, 235);
                }
            }
        }

        // 4. Акцентная рамка вебки (4px стильный контур по периметру)
        if (m_borderEnabled.load(std::memory_order_relaxed)) {
            drawBorderNv12(nv12, width, height, 4, 215, 168, 92); // мягкий бирюзово-голубой акцент
        }
    }

private:
    FrameOverlayPipCompositor() = default;

    static void drawBorderNv12(uint8_t* nv12, int w, int h, int thickness, uint8_t yVal, uint8_t uVal, uint8_t vVal) {
        const int t = (std::clamp)(thickness, 2, 16) & ~1;
        uint8_t* uv = nv12 + static_cast<size_t>(w) * h;

        for (int y = 0; y < h; ++y) {
            uint8_t* rowY = nv12 + static_cast<size_t>(y) * w;
            if (y < t || y >= h - t) {
                memset(rowY, yVal, w);
            } else {
                memset(rowY, yVal, t);
                memset(rowY + (w - t), yVal, t);
            }
        }
        const int halfH = h / 2;
        const int halfT = t / 2;
        for (int y = 0; y < halfH; ++y) {
            uint8_t* rowUV = uv + static_cast<size_t>(y) * w;
            if (y < halfT || y >= halfH - halfT) {
                for (int x = 0; x < w; x += 2) {
                    rowUV[x] = uVal;
                    rowUV[x + 1] = vVal;
                }
            } else {
                for (int x = 0; x < t; x += 2) {
                    rowUV[x] = uVal;
                    rowUV[x + 1] = vVal;
                    rowUV[w - t + x] = uVal;
                    rowUV[w - t + x + 1] = vVal;
                }
            }
        }
    }

    static void blendAlphaText(uint8_t* nv12, int w, int h, int dstX, int dstY,
                               const uint8_t* alphaMap, int tw, int th, uint8_t textY) {
        const int x0 = (std::max)(0, dstX);
        const int y0 = (std::max)(0, dstY);
        const int x1 = (std::min)(w, dstX + tw);
        const int y1 = (std::min)(h, dstY + th);
        for (int y = y0; y < y1; ++y) {
            uint8_t* rowY = nv12 + static_cast<size_t>(y) * w;
            const uint8_t* aRow = alphaMap + static_cast<size_t>(y - dstY) * tw;
            for (int x = x0; x < x1; ++x) {
                const uint8_t a = aRow[x - dstX];
                if (a == 0) continue;
                const int orig = rowY[x];
                rowY[x] = static_cast<uint8_t>(orig + ((static_cast<int>(textY) - orig) * a) / 255);
            }
        }
    }

    void drawCenterCard(uint8_t* nv12, int w, int h, const wchar_t* label) {
        const int cardW = (std::min)(w - 40, 420) & ~1;
        const int cardH = 72;
        const int x0 = ((w - cardW) / 2) & ~1;
        const int y0 = ((h - cardH) / 2) & ~1;
        for (int y = y0; y < y0 + cardH && y < h; ++y) {
            uint8_t* rowY = nv12 + static_cast<size_t>(y) * w;
            for (int x = x0; x < x0 + cardW && x < w; ++x) {
                bool isEdge = (y < y0 + 2 || y >= y0 + cardH - 2 || x < x0 + 2 || x >= x0 + cardW - 2);
                rowY[x] = isEdge ? 190 : 28;
            }
        }
        // Рендерим текст карточки через кэшированный GDI-буфер один раз
        std::lock_guard<std::mutex> lock(m_brbMtx);
        if (m_brbAlpha.empty()) {
            renderTextToAlpha(label, 24, m_brbAlpha, m_brbW, m_brbH);
        }
        if (m_brbW > 0 && m_brbH > 0) {
            blendAlphaText(nv12, w, h, x0 + (cardW - m_brbW) / 2, y0 + (cardH - m_brbH) / 2,
                           m_brbAlpha.data(), m_brbW, m_brbH, 235);
        }
    }

    static void blitNv12Rect(uint8_t* dstNv12, int dstW, int dstH,
                             const uint8_t* srcNv12, int srcW, int srcH,
                             int dstX, int dstY, int pipW, int pipH, int rotation = 0) {
        if (pipW < 32 || pipH < 32 || dstX < 0 || dstY < 0 ||
            dstX + pipW > dstW || dstY + pipH > dstH) return;

        const int rot = ((rotation % 360) + 360) % 360;
        const uint8_t* srcY = srcNv12;
        const uint8_t* srcUV = srcY + static_cast<size_t>(srcW) * srcH;
        uint8_t* dstUV = dstNv12 + static_cast<size_t>(dstW) * dstH;

        for (int y = 0; y < pipH; ++y) {
            uint8_t* dRow = dstNv12 + static_cast<size_t>(dstY + y) * dstW + dstX;
            const bool isBorderY = (y < 2 || y >= pipH - 2);
            if (rot == 0) {
                const int sy = (y * srcH) / pipH;
                const uint8_t* sRow = srcY + static_cast<size_t>(sy) * srcW;
                for (int x = 0; x < pipW; ++x) {
                    dRow[x] = (isBorderY || x < 2 || x >= pipW - 2) ? 230 : sRow[(x * srcW) / pipW];
                }
            } else if (rot == 180) {
                const int sy = srcH - 1 - (y * srcH) / pipH;
                const uint8_t* sRow = srcY + static_cast<size_t>(sy) * srcW;
                for (int x = 0; x < pipW; ++x) {
                    dRow[x] = (isBorderY || x < 2 || x >= pipW - 2) ? 230 : sRow[srcW - 1 - (x * srcW) / pipW];
                }
            } else if (rot == 90) {
                const int sx = (y * srcW) / pipH;
                for (int x = 0; x < pipW; ++x) {
                    if (isBorderY || x < 2 || x >= pipW - 2) {
                        dRow[x] = 230;
                    } else {
                        const int sy = srcH - 1 - (x * srcH) / pipW;
                        dRow[x] = srcY[static_cast<size_t>(sy) * srcW + sx];
                    }
                }
            } else { // 270
                const int sx = srcW - 1 - (y * srcW) / pipH;
                for (int x = 0; x < pipW; ++x) {
                    if (isBorderY || x < 2 || x >= pipW - 2) {
                        dRow[x] = 230;
                    } else {
                        const int sy = (x * srcH) / pipW;
                        dRow[x] = srcY[static_cast<size_t>(sy) * srcW + sx];
                    }
                }
            }
        }

        const int pipHalfH = pipH / 2;
        const int pipHalfW = pipW / 2;
        const int srcHalfH = srcH / 2;
        const int srcHalfW = srcW / 2;
        for (int y = 0; y < pipHalfH; ++y) {
            uint8_t* dRow = dstUV + static_cast<size_t>(dstY / 2 + y) * dstW + dstX;
            if (rot == 0) {
                const int sy = (y * srcHalfH) / pipHalfH;
                const uint8_t* sRow = srcUV + static_cast<size_t>(sy) * srcW;
                for (int x = 0; x < pipHalfW; ++x) {
                    const int sx = ((x * srcHalfW) / pipHalfW) * 2;
                    dRow[x * 2]     = sRow[sx];
                    dRow[x * 2 + 1] = sRow[sx + 1];
                }
            } else if (rot == 180) {
                const int sy = srcHalfH - 1 - (y * srcHalfH) / pipHalfH;
                const uint8_t* sRow = srcUV + static_cast<size_t>(sy) * srcW;
                for (int x = 0; x < pipHalfW; ++x) {
                    const int sx = (srcHalfW - 1 - (x * srcHalfW) / pipHalfW) * 2;
                    dRow[x * 2]     = sRow[sx];
                    dRow[x * 2 + 1] = sRow[sx + 1];
                }
            } else if (rot == 90) {
                const int sx = ((y * srcHalfW) / pipHalfH) * 2;
                for (int x = 0; x < pipHalfW; ++x) {
                    const int sy = srcHalfH - 1 - (x * srcHalfH) / pipHalfW;
                    const uint8_t* sRow = srcUV + static_cast<size_t>(sy) * srcW;
                    dRow[x * 2]     = sRow[sx];
                    dRow[x * 2 + 1] = sRow[sx + 1];
                }
            } else { // 270
                const int sx = (srcHalfW - 1 - (y * srcHalfW) / pipHalfH) * 2;
                for (int x = 0; x < pipHalfW; ++x) {
                    const int sy = (x * srcHalfH) / pipHalfW;
                    const uint8_t* sRow = srcUV + static_cast<size_t>(sy) * srcW;
                    dRow[x * 2]     = sRow[sx];
                    dRow[x * 2 + 1] = sRow[sx + 1];
                }
            }
        }
    }

    static void detectActiveHorizontalStrip(const uint8_t* nv12, int w, int h, int& outX0, int& outX1) {
        outX0 = 0;
        outX1 = w;
        if (!nv12 || w < 64 || h < 64) return;
        const int yStart = h / 6;
        const int yEnd = (h * 5) / 6;
        const int yStep = (std::max)(1, (yEnd - yStart) / 24);

        auto colIsActive = [&](int x) -> bool {
            for (int y = yStart; y < yEnd; y += yStep) {
                if (nv12[static_cast<size_t>(y) * w + x] > 22) return true;
            }
            return false;
        };

        int left = 0;
        while (left < w / 2 && !colIsActive(left)) left += 2;
        int right = w - 2;
        while (right > w / 2 && !colIsActive(right)) right -= 2;

        if (right - left >= 64 && (left > 16 || (w - right) > 16)) {
            outX0 = left & ~1;
            outX1 = ((std::min)(w, right + 2)) & ~1;
        }
    }

    void applyMainTransformNv12(uint8_t* nv12, int width, int height) {
        bool isCustom = false;
        float mx = 0.0f, my = 0.0f, mw = 1.0f, mh = 1.0f;
        {
            std::lock_guard<std::mutex> lock(m_pipMtx);
            isCustom = m_mainCustom;
            mx = m_mainX;
            my = m_mainY;
            mw = m_mainW;
            mh = m_mainH;
        }

        int srcX0 = 0, srcX1 = width;
        if (g_isStreamActive.load(std::memory_order_relaxed)) {
            // Детерминированные границы кадра по ориентации/пропорциям (0 дёрганья даже в полной темноте)
            computeDeterministicMainStrip(width, srcX0, srcX1);
        } else {
            detectActiveHorizontalStrip(nv12, width, height, srcX0, srcX1);
        }
        const int activeW = (std::max)(32, srcX1 - srcX0);

        {
            std::lock_guard<std::mutex> lock(m_pipMtx);
            m_lastMainActiveX = static_cast<float>(srcX0) / static_cast<float>(width);
            m_lastMainActiveW = static_cast<float>(activeW) / static_cast<float>(width);
        }

        if (!isCustom) return;

        const size_t yCount = static_cast<size_t>(width) * height;
        const size_t totalBytes = yCount + yCount / 2;
        m_mainScratch.resize(totalBytes);
        memcpy(m_mainScratch.data(), nv12, totalBytes);

        // Очищаем фон в чёрный (NV12)
        memset(nv12, 16, yCount);
        memset(nv12 + yCount, 128, yCount / 2);

        const int dstW = (std::clamp)(static_cast<int>(mw * static_cast<float>(width)) & ~1, 32, width & ~1);
        const int dstH = (std::clamp)(static_cast<int>(mh * static_cast<float>(height)) & ~1, 32, height & ~1);
        const int dstX = (std::clamp)(static_cast<int>(mx * static_cast<float>(width)) & ~1, 0, (width - dstW) & ~1) & ~1;
        const int dstY = (std::clamp)(static_cast<int>(my * static_cast<float>(height)) & ~1, 0, (height - dstH) & ~1) & ~1;

        const uint8_t* srcY = m_mainScratch.data();
        const uint8_t* srcUV = srcY + yCount;
        uint8_t* dstUV = nv12 + yCount;

        for (int y = 0; y < dstH; ++y) {
            const int sy = (y * height) / dstH;
            const uint8_t* sRow = srcY + static_cast<size_t>(sy) * width + srcX0;
            uint8_t* dRow = nv12 + static_cast<size_t>(dstY + y) * width + dstX;
            for (int x = 0; x < dstW; ++x) {
                dRow[x] = sRow[(x * activeW) / dstW];
            }
        }
        const int dstHalfH = dstH / 2;
        const int dstHalfW = dstW / 2;
        const int srcHalfH = height / 2;
        const int activeHalfW = activeW / 2;
        for (int y = 0; y < dstHalfH; ++y) {
            const int sy = (y * srcHalfH) / dstHalfH;
            const uint8_t* sRow = srcUV + static_cast<size_t>(sy) * width + srcX0;
            uint8_t* dRow = dstUV + static_cast<size_t>(dstY / 2 + y) * width + dstX;
            for (int x = 0; x < dstHalfW; ++x) {
                const int sx = ((x * activeHalfW) / dstHalfW) * 2;
                dRow[x * 2]     = sRow[sx];
                dRow[x * 2 + 1] = sRow[sx + 1];
            }
        }
    }

    void compositeAllLayersNv12(uint8_t* dstNv12, int dstW, int dstH) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        if (m_layers.empty()) return;
        const uint64_t now = GetTickCount64();
        const int margin = 20;
        const int gap = 12;
        int cornerOffsetY[6] = { 0, 0, 0, 0, 0, 0 };

        for (auto& layer : m_layers) {
            if (!layer.visible || layer.nv12Buf.empty() || layer.srcW < 16 || layer.srcH < 16) continue;
            if (now - layer.lastTick > 5000) continue;

            const int effRot = (layer.autoRotation + layer.rotation) % 360;
            const bool swapped = (effRot == 90 || effRot == 270);
            const int effW = swapped ? layer.srcH : layer.srcW;
            const int effH = swapped ? layer.srcW : layer.srcH;

            int pipW = 0;
            int pipH = 0;
            if (layer.customSize) {
                pipW = (std::clamp)(static_cast<int>(layer.customW * static_cast<float>(dstW)) & ~1, 32, dstW & ~1);
                pipH = (std::clamp)(static_cast<int>(layer.customH * static_cast<float>(dstH)) & ~1, 32, dstH & ~1);
            } else {
                if (effW >= effH) {
                    pipW = ((dstW * layer.scalePct) / 100) & ~1;
                    pipH = ((pipW * effH) / effW) & ~1;
                } else {
                    // Для вертикального (9:16) телефона масштабируем по высоте, чтобы размер был визуально пропорционален
                    pipH = ((dstH * (std::min)(85, (layer.scalePct * 14) / 10)) / 100) & ~1;
                    pipW = ((pipH * effW) / effH) & ~1;
                }
                const int maxPipH = ((dstH * 85) / 100) & ~1;
                if (pipH > maxPipH && maxPipH >= 32) {
                    pipH = maxPipH;
                    pipW = ((pipH * effW) / effH) & ~1;
                }
                if (pipW > dstW - 8) {
                    pipW = (dstW - 8) & ~1;
                    pipH = ((pipW * effH) / effW) & ~1;
                }
            }
            if (pipW < 32 || pipH < 32 || pipW > dstW || pipH > dstH) continue;

            int dstX = margin;
            int dstY = margin;
            if (layer.customPos) {
                dstX = static_cast<int>(layer.posX * static_cast<float>(dstW)) & ~1;
                dstY = static_cast<int>(layer.posY * static_cast<float>(dstH)) & ~1;
            } else {
                const int c = (std::clamp)(layer.corner, 0, 5);
                if (c == 0) { // Правый низ
                    dstX = (dstW - pipW - margin) & ~1;
                    dstY = (dstH - pipH - margin - cornerOffsetY[c]) & ~1;
                } else if (c == 1) { // Левый низ
                    dstX = margin & ~1;
                    dstY = (dstH - pipH - margin - cornerOffsetY[c]) & ~1;
                } else if (c == 2) { // Правый верх
                    dstX = (dstW - pipW - margin) & ~1;
                    dstY = (margin + cornerOffsetY[c]) & ~1;
                } else if (c == 3) { // Левый верх
                    dstX = margin & ~1;
                    dstY = (margin + cornerOffsetY[c]) & ~1;
                } else if (c == 4) { // Низ центр
                    dstX = ((dstW - pipW) / 2) & ~1;
                    dstY = (dstH - pipH - margin - cornerOffsetY[c]) & ~1;
                } else { // Верх центр (5)
                    dstX = ((dstW - pipW) / 2) & ~1;
                    dstY = (margin + cornerOffsetY[c]) & ~1;
                }
                cornerOffsetY[c] += pipH + gap;
            }
            dstX = (std::clamp)(dstX, 0, (dstW - pipW) & ~1) & ~1;
            dstY = (std::clamp)(dstY, 0, (dstH - pipH) & ~1) & ~1;

            layer.lastRectX = static_cast<float>(dstX) / static_cast<float>(dstW);
            layer.lastRectY = static_cast<float>(dstY) / static_cast<float>(dstH);
            layer.lastRectW = static_cast<float>(pipW) / static_cast<float>(dstW);
            layer.lastRectH = static_cast<float>(pipH) / static_cast<float>(dstH);

            blitNv12Rect(dstNv12, dstW, dstH, layer.nv12Buf.data(), layer.srcW, layer.srcH,
                         dstX, dstY, pipW, pipH, effRot);
        }
    }

    void compositePipNv12(uint8_t* dstNv12, int dstW, int dstH) {
        std::lock_guard<std::mutex> lock(m_pipMtx);
        if (m_pipBuf.empty() || m_pipSrcW < 16 || m_pipSrcH < 16) return;
        if (GetTickCount64() - m_pipLastTick > 5000) return;

        const int pct = m_pipScalePct.load(std::memory_order_relaxed);
        int pipW = ((dstW * pct) / 100) & ~1;
        int pipH = ((pipW * m_pipSrcH) / m_pipSrcW) & ~1;
        if (pipW < 32 || pipH < 32 || pipW >= dstW - 32 || pipH >= dstH - 32) return;

        const int margin = 24;
        const int corner = m_pipCorner.load(std::memory_order_relaxed);
        const int dstX = ((corner == 0 || corner == 2) ? (dstW - pipW - margin) : margin) & ~1;
        const int dstY = ((corner == 0 || corner == 1) ? (dstH - pipH - margin) : margin) & ~1;
        blitNv12Rect(dstNv12, dstW, dstH, m_pipBuf.data(), m_pipSrcW, m_pipSrcH, dstX, dstY, pipW, pipH);
    }

    void computeWatermarkRectLocked(int frameW, int frameH, int& dstX, int& dstY) {
        if (frameW <= 0) frameW = 1280;
        if (frameH <= 0) frameH = 720;
        if (!m_wmCustom) {
            dstX = (std::max)(16, frameW - m_wmW - 24);
            dstY = 20;
        } else {
            const int maxX = (std::max)(0, frameW - m_wmW);
            const int maxY = (std::max)(0, frameH - m_wmH);
            dstX = (std::clamp)(static_cast<int>(std::lround(m_wmX * static_cast<float>(frameW))), 0, maxX);
            dstY = (std::clamp)(static_cast<int>(std::lround(m_wmY * static_cast<float>(frameH))), 0, maxY);
        }
        m_wmActualX = static_cast<float>(dstX) / static_cast<float>(frameW);
        m_wmActualY = static_cast<float>(dstY) / static_cast<float>(frameH);
        m_wmActualW = static_cast<float>(m_wmW) / static_cast<float>(frameW);
        m_wmActualH = static_cast<float>(m_wmH) / static_cast<float>(frameH);
    }

    void rebuildWatermarkAlphaLocked() {
        m_watermarkDirty = false;
        m_wmAlpha.clear();
        m_wmW = 0;
        m_wmH = 0;
        if (m_watermarkText.empty()) return;

        int wlen = MultiByteToWideChar(CP_UTF8, 0, m_watermarkText.c_str(), -1, nullptr, 0);
        if (wlen <= 1) return;
        std::wstring wtext(static_cast<size_t>(wlen - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, m_watermarkText.c_str(), -1, wtext.data(), wlen);
        const int fontPx = (std::clamp)(static_cast<int>(std::lround(22.0f * m_wmScale)), 12, 96);
        m_wmRenderedFontPx = fontPx;
        renderTextToAlpha(wtext.c_str(), fontPx, m_wmAlpha, m_wmW, m_wmH);
    }

    static void renderTextToAlpha(const wchar_t* text, int fontPx, std::vector<uint8_t>& outAlpha, int& outW, int& outH) {
        outAlpha.clear();
        outW = 0;
        outH = 0;
        if (!text || !text[0]) return;

        HDC hdc = CreateCompatibleDC(nullptr);
        if (!hdc) return;
        HFONT hFont = CreateFontW(-fontPx, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(hdc, hFont);
        SIZE sz{};
        GetTextExtentPoint32W(hdc, text, static_cast<int>(wcslen(text)), &sz);
        int w = (std::clamp)(static_cast<int>(sz.cx) + 16, 16, 1280);
        int h = (std::clamp)(static_cast<int>(sz.cy) + 8, 16, 180);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP hBmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hBmp && bits) {
            HGDIOBJ oldBmp = SelectObject(hdc, hBmp);
            memset(bits, 0, static_cast<size_t>(w) * h * 4);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(255, 255, 255));
            RECT rc{ 8, 4, w - 8, h - 4 };
            DrawTextW(hdc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            GdiFlush();

            outAlpha.resize(static_cast<size_t>(w) * h);
            const uint8_t* px = static_cast<const uint8_t*>(bits);
            for (int i = 0; i < w * h; ++i) {
                outAlpha[i] = px[i * 4 + 2]; // R channel as antialiased alpha
            }
            outW = w;
            outH = h;
            SelectObject(hdc, oldBmp);
        }
        if (hBmp) DeleteObject(hBmp);
        SelectObject(hdc, oldFont);
        if (hFont) DeleteObject(hFont);
        DeleteDC(hdc);
    }

    std::atomic<bool> m_borderEnabled{ false };
    std::atomic<bool> m_brbMode{ false };
    std::mutex m_mtx;
    std::string m_watermarkText;
    bool m_watermarkDirty = false;
    std::vector<uint8_t> m_wmAlpha;
    int m_wmW = 0, m_wmH = 0;
    bool m_wmCustom = false;
    float m_wmX = 0.0f, m_wmY = 0.0f, m_wmScale = 1.0f;
    float m_wmActualX = 0.0f, m_wmActualY = 0.0f, m_wmActualW = 0.0f, m_wmActualH = 0.0f;
    int m_wmRenderedFontPx = 22;
    int m_lastFrameW = 1280, m_lastFrameH = 720;

    std::mutex m_brbMtx;
    std::vector<uint8_t> m_brbAlpha;
    int m_brbW = 0, m_brbH = 0;

    struct CameraLayer {
        std::string id;
        std::string sourceType;
        std::string sourceId;
        std::string name;
        bool visible = true;
        int corner = 0;
        int scalePct = 28;
        int autoRotation = 0;
        int rotation = 0;
        bool customPos = false;
        float posX = 0.0f;
        float posY = 0.0f;
        bool customSize = false;
        float customW = 0.0f;
        float customH = 0.0f;
        float lastRectX = 0.0f;
        float lastRectY = 0.0f;
        float lastRectW = 0.28f;
        float lastRectH = 0.28f;
        int srcW = 0, srcH = 0;
        uint64_t lastTick = 0;
        std::string status;
        std::vector<uint8_t> nv12Buf;
    };

    void refreshHasVisibleLayersLocked() {
        bool any = false;
        for (const auto& l : m_layers) {
            if (l.visible) { any = true; break; }
        }
        m_hasVisibleLayers.store(any, std::memory_order_relaxed);
    }

    std::atomic<bool> m_hasVisibleLayers{ false };
    std::atomic<bool> m_hasMainTransform{ false };
    bool m_mainCustom = false;
    float m_mainX = 0.0f, m_mainY = 0.0f, m_mainW = 1.0f, m_mainH = 1.0f;
    float m_lastMainActiveX = 0.0f, m_lastMainActiveW = 1.0f;
    std::vector<uint8_t> m_mainScratch;
    std::atomic<bool> m_pipEnabled{ false };
    std::atomic<int> m_pipCorner{ 0 };
    std::atomic<int> m_pipScalePct{ 28 };
    std::mutex m_pipMtx;
    std::vector<CameraLayer> m_layers;
    std::vector<uint8_t> m_pipBuf;
    int m_pipSrcW = 0, m_pipSrcH = 0;
    uint64_t m_pipLastTick = 0;
};
