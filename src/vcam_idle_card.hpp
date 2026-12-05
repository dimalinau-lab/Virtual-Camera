#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>

/**
 * @brief Cached GDI studio placeholder card renderer for VirtualCam.dll.
 * Generates the VCAM Studio Split idle screen once per resolution and outputs NV12/I420/RGB24 via fast memcpy.
 */
class VcamIdleCardRenderer {
public:
    static VcamIdleCardRenderer& instance() {
        static VcamIdleCardRenderer inst;
        return inst;
    }

    bool copyNv12(uint8_t* dst, uint32_t width, uint32_t height) {
        if (!dst || width < 2 || height < 2 || (width & 1) || (height & 1)) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        ensureNv12(width, height);
        const size_t sz = static_cast<size_t>(width) * height * 3 / 2;
        if (m_nv12.size() < sz) return false;
        memcpy(dst, m_nv12.data(), sz);
        return true;
    }

    bool copyI420(uint8_t* dst, uint32_t width, uint32_t height) {
        if (!dst || width < 2 || height < 2 || (width & 1) || (height & 1)) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        ensureNv12(width, height);
        const size_t ySize = static_cast<size_t>(width) * height;
        const size_t total = ySize * 3 / 2;
        if (m_i420.size() != total) {
            m_i420.resize(total);
            memcpy(m_i420.data(), m_nv12.data(), ySize);
            const uint8_t* uv = m_nv12.data() + ySize;
            uint8_t* uDst = m_i420.data() + ySize;
            uint8_t* vDst = uDst + (ySize / 4);
            for (size_t i = 0; i < ySize / 4; ++i) {
                uDst[i] = uv[i * 2];
                vDst[i] = uv[i * 2 + 1];
            }
        }
        memcpy(dst, m_i420.data(), total);
        return true;
    }

    bool copyRgb24BottomUp(uint8_t* dst, uint32_t width, uint32_t height) {
        if (!dst || width < 2 || height < 2 || (width & 1) || (height & 1)) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        ensureNv12(width, height);
        const size_t rgbSize = static_cast<size_t>(width) * height * 3;
        if (m_rgb24.size() != rgbSize) {
            m_rgb24.resize(rgbSize);
            const uint8_t* yPlane = m_nv12.data();
            const uint8_t* uvPlane = yPlane + static_cast<size_t>(width) * height;
            auto clampU8 = [](int v) -> uint8_t {
                return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
            };
            for (uint32_t y = 0; y < height; ++y) {
                const uint8_t* yRow = yPlane + static_cast<size_t>(y) * width;
                const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * width;
                uint8_t* dstRow = m_rgb24.data() + static_cast<size_t>(height - 1 - y) * width * 3;
                for (uint32_t x = 0; x < width; x += 2) {
                    int uVal = static_cast<int>(uvRow[x]) - 128;
                    int vVal = static_cast<int>(uvRow[x + 1]) - 128;
                    int rCoeff = 409 * vVal + 128;
                    int gCoeff = -100 * uVal - 208 * vVal + 128;
                    int bCoeff = 516 * uVal + 128;

                    int y0 = (static_cast<int>(yRow[x]) - 16) * 298;
                    dstRow[x * 3]     = clampU8((y0 + bCoeff) >> 8);
                    dstRow[x * 3 + 1] = clampU8((y0 + gCoeff) >> 8);
                    dstRow[x * 3 + 2] = clampU8((y0 + rCoeff) >> 8);

                    int y1 = (static_cast<int>(yRow[x + 1]) - 16) * 298;
                    dstRow[x * 3 + 3] = clampU8((y1 + bCoeff) >> 8);
                    dstRow[x * 3 + 4] = clampU8((y1 + gCoeff) >> 8);
                    dstRow[x * 3 + 5] = clampU8((y1 + rCoeff) >> 8);
                }
            }
        }
        memcpy(dst, m_rgb24.data(), rgbSize);
        return true;
    }

private:
    VcamIdleCardRenderer() = default;

    void ensureNv12(uint32_t w, uint32_t h) {
        if (m_width == w && m_height == h && !m_nv12.empty()) return;
        m_width = w;
        m_height = h;
        m_i420.clear();
        m_rgb24.clear();

        const size_t ySize = static_cast<size_t>(w) * h;
        m_nv12.assign(ySize * 3 / 2, 0x80);
        memset(m_nv12.data(), 0x10, ySize);

        HDC memDc = CreateCompatibleDC(nullptr);
        if (!memDc) return;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* pBits = nullptr;
        HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &pBits, nullptr, 0);
        if (!dib || !pBits) {
            if (dib) DeleteObject(dib);
            DeleteDC(memDc);
            return;
        }

        HGDIOBJ oldBmp = SelectObject(memDc, dib);

        // 1. Dark studio canvas & subtle grid
        RECT fullRc{ 0, 0, static_cast<LONG>(w), static_cast<LONG>(h) };
        HBRUSH bgBrush = CreateSolidBrush(RGB(10, 11, 14));
        FillRect(memDc, &fullRc, bgBrush);
        DeleteObject(bgBrush);

        const float scale = (std::min)(
            static_cast<float>(w) / 1280.0f,
            static_cast<float>(h) / 720.0f);
        auto px = [scale](int base) -> int {
            return (std::max)(1, static_cast<int>(base * scale + 0.5f));
        };

        HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(18, 19, 24));
        HGDIOBJ oldPen = SelectObject(memDc, gridPen);
        const int gridStep = (std::max)(16, px(48));
        for (int gx = 0; gx < static_cast<int>(w); gx += gridStep) {
            MoveToEx(memDc, gx, 0, nullptr);
            LineTo(memDc, gx, static_cast<int>(h));
        }
        for (int gy = 0; gy < static_cast<int>(h); gy += gridStep) {
            MoveToEx(memDc, 0, gy, nullptr);
            LineTo(memDc, static_cast<int>(w), gy);
        }
        SelectObject(memDc, oldPen);
        DeleteObject(gridPen);

        // 2. Measure header, link pill & right QR column (Studio Split / Option B)
        HFONT titleFont = CreateFontW(
            -px(68), 0, 0, 0, FW_EXTRABOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(memDc, titleFont);
        TEXTMETRICW titleTm{};
        GetTextMetricsW(memDc, &titleTm);
        SIZE titleSz{};
        GetTextExtentPoint32W(memDc, L"VCAM", 4, &titleSz);
        const int titleVisualH = (std::max)(1, static_cast<int>(titleTm.tmAscent - titleTm.tmInternalLeading));

        // Version 3 QR (29x29 modules) with 2-module quiet zone = 33x33 for:
        // https://github.com/dimalinau-lab/Virtual-Camera
        static constexpr int kQrSize = 33;
        static constexpr uint64_t kQrRows[kQrSize] = {
            0x000000000ULL, 0x000000000ULL, 0x07F18B9FCULL, 0x041516104ULL,
            0x05D403974ULL, 0x05D68B574ULL, 0x05D7D5574ULL, 0x041451904ULL,
            0x07F5555FCULL, 0x000114800ULL, 0x00C29DB8CULL, 0x036BB14E8ULL,
            0x004126F98ULL, 0x008C732A4ULL, 0x043625F20ULL, 0x0677CDE10ULL,
            0x01CCF0BDCULL, 0x056335C88ULL, 0x01AA8D510ULL, 0x07732B81CULL,
            0x04C3EFDACULL, 0x0014362D4ULL, 0x077EB154CULL, 0x00C433C00ULL,
            0x01D669DFCULL, 0x064610504ULL, 0x00FF67174ULL, 0x058FE2974ULL,
            0x03FE21974ULL, 0x05B000D04ULL, 0x01729E5FCULL, 0x000000000ULL,
            0x000000000ULL,
        };

        HFONT linkFont = CreateFontW(
            -px(17), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            FIXED_PITCH | FF_MODERN, L"Consolas");
        SelectObject(memDc, linkFont);
        const wchar_t* urlText = L"github.com/dimalinau-lab/Virtual-Camera";
        const int urlLen = static_cast<int>(wcslen(urlText));
        SIZE urlSz{};
        GetTextExtentPoint32W(memDc, urlText, urlLen, &urlSz);

        const int padX = (std::max)(8, px(14));
        const int padY = (std::max)(5, px(9));
        const int pillW = urlSz.cx + padX * 2;
        const int pillH = urlSz.cy + padY * 2;

        // Prominent QR block in right column (minimum 2px per module so 360p previews also scan)
        const int qrMod = (std::max)(2, static_cast<int>(3.0f * scale + 0.5f));
        const int qrInner = kQrSize * qrMod;
        const int qrPad = (std::max)(3, px(6));
        const int qrBox = qrInner + qrPad * 2;

        const int leftMargin = px(34);
        const int barW = (std::max)(3, px(5));
        const int barGap = px(18);
        const int leftContentW = (std::max)(static_cast<int>(titleSz.cx), pillW);
        const int colGap = px(28);
        const int rightZoneW = qrBox + px(60);

        const int textTitleToPill = px(20);
        const int leftBlockH = titleVisualH + textTitleToPill + pillH;
        const int contentH = (std::max)(leftBlockH, qrBox) + px(94);
        const int contentW = leftMargin + barW + barGap + leftContentW + colGap + rightZoneW;

        // 3. Centered Bento Split card
        const int cardW = (std::min)(static_cast<int>(w) - px(32), (std::max)(px(680), contentW));
        const int cardH = (std::min)(static_cast<int>(h) - px(32), (std::max)(px(210), contentH));
        const int cx = static_cast<int>(w) / 2;
        const int cy = static_cast<int>(h) / 2;
        const int cardLeft = cx - cardW / 2;
        const int cardTop = cy - cardH / 2;
        const int cardRight = cardLeft + cardW;
        const int cardBottom = cardTop + cardH;

        HBRUSH cardBrush = CreateSolidBrush(RGB(21, 22, 28));
        HPEN cardPen = CreatePen(PS_SOLID, (std::max)(1, px(2)), RGB(46, 48, 58));
        HGDIOBJ prevBrush = SelectObject(memDc, cardBrush);
        HGDIOBJ prevPen = SelectObject(memDc, cardPen);
        const int rad = px(22);
        RoundRect(memDc, cardLeft, cardTop, cardRight, cardBottom, rad, rad);
        SelectObject(memDc, prevBrush);
        SelectObject(memDc, prevPen);
        DeleteObject(cardBrush);
        DeleteObject(cardPen);

        SetBkMode(memDc, TRANSPARENT);

        // 4. Left column: signature vertical rose bar + "VCAM" + link pill
        const int barX = cardLeft + leftMargin;
        const int blockVisualTop = cy - leftBlockH / 2;
        const int barTop = blockVisualTop - px(4);
        const int barBottom = blockVisualTop + leftBlockH + px(4);

        HBRUSH barBrush = CreateSolidBrush(RGB(225, 29, 72));
        HPEN barPen = CreatePen(PS_SOLID, 1, RGB(225, 29, 72));
        prevBrush = SelectObject(memDc, barBrush);
        prevPen = SelectObject(memDc, barPen);
        RoundRect(memDc, barX, barTop, barX + barW, barBottom, barW, barW);
        SelectObject(memDc, prevBrush);
        SelectObject(memDc, prevPen);
        DeleteObject(barBrush);
        DeleteObject(barPen);

        const int leftX = barX + barW + barGap;
        SelectObject(memDc, titleFont);
        SetTextColor(memDc, RGB(255, 255, 255));
        TextOutW(memDc, leftX, blockVisualTop - static_cast<int>(titleTm.tmInternalLeading), L"VCAM", 4);

        const int pillLeft = leftX;
        const int pillTop = blockVisualTop + titleVisualH + textTitleToPill;
        const int pillRad = px(10);

        HBRUSH pillBrush = CreateSolidBrush(RGB(31, 33, 41));
        HPEN pillPen = CreatePen(PS_SOLID, 1, RGB(54, 56, 70));
        prevBrush = SelectObject(memDc, pillBrush);
        prevPen = SelectObject(memDc, pillPen);
        RoundRect(memDc, pillLeft, pillTop, pillLeft + pillW, pillTop + pillH, pillRad, pillRad);
        SelectObject(memDc, prevBrush);
        SelectObject(memDc, prevPen);
        DeleteObject(pillBrush);
        DeleteObject(pillPen);

        SelectObject(memDc, linkFont);
        SetTextColor(memDc, RGB(212, 212, 220));
        TextOutW(memDc, pillLeft + padX, pillTop + padY, urlText, urlLen);

        // 5. Vertical column divider + large scannable QR block on the right
        const int divX = cardRight - rightZoneW;
        HPEN divPen = CreatePen(PS_SOLID, 1, RGB(40, 42, 52));
        prevPen = SelectObject(memDc, divPen);
        MoveToEx(memDc, divX, cardTop + px(26), nullptr);
        LineTo(memDc, divX, cardBottom - px(26));
        SelectObject(memDc, prevPen);
        DeleteObject(divPen);

        const int qrLeft = divX + (rightZoneW - qrBox) / 2;
        const int qrTop = cy - qrBox / 2;
        HBRUSH qrBgBrush = CreateSolidBrush(RGB(252, 252, 255));
        HPEN qrBgPen = CreatePen(PS_SOLID, 1, RGB(72, 74, 88));
        prevBrush = SelectObject(memDc, qrBgBrush);
        prevPen = SelectObject(memDc, qrBgPen);
        const int qrRad = px(14);
        RoundRect(memDc, qrLeft, qrTop, qrLeft + qrBox, qrTop + qrBox, qrRad, qrRad);
        SelectObject(memDc, prevBrush);
        SelectObject(memDc, prevPen);
        DeleteObject(qrBgBrush);
        DeleteObject(qrBgPen);

        HBRUSH qrModBrush = CreateSolidBrush(RGB(11, 11, 15));
        const int qrOriginX = qrLeft + qrPad;
        const int qrOriginY = qrTop + qrPad;
        for (int r = 0; r < kQrSize; ++r) {
            const uint64_t rowBits = kQrRows[r];
            for (int c = 0; c < kQrSize; ++c) {
                if (rowBits & (1ULL << c)) {
                    RECT modRc{
                        qrOriginX + c * qrMod,
                        qrOriginY + r * qrMod,
                        qrOriginX + (c + 1) * qrMod,
                        qrOriginY + (r + 1) * qrMod
                    };
                    FillRect(memDc, &modRc, qrModBrush);
                }
            }
        }
        DeleteObject(qrModBrush);

        SelectObject(memDc, oldFont);
        DeleteObject(titleFont);
        DeleteObject(linkFont);

        GdiFlush();

        // Convert top-down 32bpp BGRA DIB into BT.601 limited-range NV12
        const uint8_t* bgra = static_cast<const uint8_t*>(pBits);
        uint8_t* yPlane = m_nv12.data();
        uint8_t* uvPlane = yPlane + ySize;
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* row = bgra + static_cast<size_t>(y) * w * 4;
            uint8_t* yOut = yPlane + static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; ++x) {
                int b = row[x * 4];
                int g = row[x * 4 + 1];
                int r = row[x * 4 + 2];
                int yVal = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
                yOut[x] = static_cast<uint8_t>(yVal < 16 ? 16 : (yVal > 235 ? 235 : yVal));
            }
            if ((y & 1) == 0 && (y + 1) < h) {
                const uint8_t* row2 = bgra + static_cast<size_t>(y + 1) * w * 4;
                uint8_t* uvOut = uvPlane + static_cast<size_t>(y / 2) * w;
                for (uint32_t x = 0; x + 1 < w; x += 2) {
                    int b = (row[x * 4] + row[x * 4 + 4] + row2[x * 4] + row2[x * 4 + 4]) >> 2;
                    int g = (row[x * 4 + 1] + row[x * 4 + 5] + row2[x * 4 + 1] + row2[x * 4 + 5]) >> 2;
                    int r = (row[x * 4 + 2] + row[x * 4 + 6] + row2[x * 4 + 2] + row2[x * 4 + 6]) >> 2;
                    int uVal = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                    int vVal = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                    uvOut[x]     = static_cast<uint8_t>(uVal < 16 ? 16 : (uVal > 240 ? 240 : uVal));
                    uvOut[x + 1] = static_cast<uint8_t>(vVal < 16 ? 16 : (vVal > 240 ? 240 : vVal));
                }
            }
        }

        SelectObject(memDc, oldBmp);
        DeleteObject(dib);
        DeleteDC(memDc);
    }

    std::mutex m_mutex;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    std::vector<uint8_t> m_nv12;
    std::vector<uint8_t> m_i420;
    std::vector<uint8_t> m_rgb24;
};
