#pragma once
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

static inline uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Fast SSE2 NV12 -> I420 conversion (zero color-space math: Y memcpy + interleaved UV split)
static inline void ConvertNV12toI420(const uint8_t* yPlane, const uint8_t* uvPlane, uint8_t* i420Dst, int width, int height) {
    const size_t yBytes = static_cast<size_t>(width) * height;
    const size_t uvBytes = yBytes / 2;
    const size_t chromaBytes = yBytes / 4;

    memcpy(i420Dst, yPlane, yBytes);

    uint8_t* uDst = i420Dst + yBytes;
    uint8_t* vDst = uDst + chromaBytes;

    size_t i = 0;
    const __m128i maskLow = _mm_set1_epi16(0x00FF);
    for (; i + 32 <= uvBytes; i += 32) {
        __m128i c0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(uvPlane + i));
        __m128i c1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(uvPlane + i + 16));

        __m128i u0 = _mm_and_si128(c0, maskLow);
        __m128i u1 = _mm_and_si128(c1, maskLow);
        __m128i v0 = _mm_srli_epi16(c0, 8);
        __m128i v1 = _mm_srli_epi16(c1, 8);

        __m128i uPacked = _mm_packus_epi16(u0, u1);
        __m128i vPacked = _mm_packus_epi16(v0, v1);

        _mm_storeu_si128(reinterpret_cast<__m128i*>(uDst + (i >> 1)), uPacked);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(vDst + (i >> 1)), vPacked);
    }

    for (; i + 1 < uvBytes; i += 2) {
        size_t dstIdx = i >> 1;
        uDst[dstIdx] = uvPlane[i];
        vDst[dstIdx] = uvPlane[i + 1];
    }
}

// Fast NV12 -> packed YUY2 (Y0 U Y1 V) conversion without color-space math
static inline void ConvertNV12toYUY2(const uint8_t* yPlane, const uint8_t* uvPlane, uint8_t* yuy2Dst, int width, int height) {
    if (!yPlane || !uvPlane || !yuy2Dst || width <= 0 || height <= 0) return;

    for (int y = 0; y < height; ++y) {
        const uint8_t* yRow = yPlane + static_cast<size_t>(y) * width;
        const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * width;
        uint8_t* dstRow = yuy2Dst + static_cast<size_t>(y) * width * 2;

        int x = 0;
        for (; x + 16 <= width; x += 16) {
            __m128i yVec = _mm_loadu_si128(reinterpret_cast<const __m128i*>(yRow + x));
            __m128i uvVec = _mm_loadu_si128(reinterpret_cast<const __m128i*>(uvRow + x));
            __m128i lo = _mm_unpacklo_epi8(yVec, uvVec);
            __m128i hi = _mm_unpackhi_epi8(yVec, uvVec);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 2), lo);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 2 + 16), hi);
        }
        for (; x + 1 < width; x += 2) {
            dstRow[x * 2]     = yRow[x];
            dstRow[x * 2 + 1] = uvRow[x];
            dstRow[x * 2 + 2] = yRow[x + 1];
            dstRow[x * 2 + 3] = uvRow[x + 1];
        }
    }
}

// Fast NV12 scaler: SSE2 2x2 box downscale for exact 2:1 (e.g. 1280x720 -> 640x360), fixed-point bilinear otherwise
static inline void ScaleNV12(const uint8_t* src, int srcW, int srcH, uint8_t* dst, int dstW, int dstH) {
    if (!src || !dst || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;

    if (srcW == dstW && srcH == dstH) {
        memcpy(dst, src, static_cast<size_t>(dstW) * dstH * 3 / 2);
        return;
    }

    const uint8_t* srcY = src;
    const uint8_t* srcUV = src + static_cast<size_t>(srcW) * srcH;
    uint8_t* dstY = dst;
    uint8_t* dstUV = dst + static_cast<size_t>(dstW) * dstH;

    if (srcW == dstW * 2 && srcH == dstH * 2) {
        const __m128i maskLow = _mm_set1_epi16(0x00FF);
        const __m128i ones = _mm_set1_epi16(1);

        for (int y = 0; y < dstH; ++y) {
            const uint8_t* r0 = srcY + static_cast<size_t>(y * 2) * srcW;
            const uint8_t* r1 = r0 + srcW;
            uint8_t* out = dstY + static_cast<size_t>(y) * dstW;

            int x = 0;
            for (; x + 16 <= dstW; x += 16) {
                __m128i a0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r0 + x * 2));
                __m128i b0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1 + x * 2));
                __m128i a1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r0 + x * 2 + 16));
                __m128i b1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(r1 + x * 2 + 16));

                __m128i v0 = _mm_avg_epu8(a0, b0);
                __m128i v1 = _mm_avg_epu8(a1, b1);

                __m128i even0 = _mm_and_si128(v0, maskLow);
                __m128i odd0 = _mm_srli_epi16(v0, 8);
                __m128i avg0 = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(even0, odd0), ones), 1);

                __m128i even1 = _mm_and_si128(v1, maskLow);
                __m128i odd1 = _mm_srli_epi16(v1, 8);
                __m128i avg1 = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(even1, odd1), ones), 1);

                _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), _mm_packus_epi16(avg0, avg1));
            }
            for (; x < dstW; ++x) {
                int sx = x * 2;
                out[x] = static_cast<uint8_t>((r0[sx] + r0[sx + 1] + r1[sx] + r1[sx + 1] + 2) >> 2);
            }
        }

        const int dstUvPairs = dstW / 2;
        const int dstUvH = dstH / 2;
        for (int y = 0; y < dstUvH; ++y) {
            const uint8_t* r0 = srcUV + static_cast<size_t>(y * 2) * srcW;
            const uint8_t* r1 = r0 + srcW;
            uint8_t* out = dstUV + static_cast<size_t>(y) * dstW;
            for (int x = 0; x < dstUvPairs; ++x) {
                int sx = x * 4;
                out[x * 2]     = static_cast<uint8_t>((r0[sx] + r0[sx + 2] + r1[sx] + r1[sx + 2] + 2) >> 2);
                out[x * 2 + 1] = static_cast<uint8_t>((r0[sx + 1] + r0[sx + 3] + r1[sx + 1] + r1[sx + 3] + 2) >> 2);
            }
        }
        return;
    }

    // General fixed-point bilinear NV12 scaler (e.g. 1280x720 -> 960x540)
    const uint32_t stepX = (dstW > 1) ? ((static_cast<uint32_t>(srcW - 1) << 16) / static_cast<uint32_t>(dstW - 1)) : 0;
    const uint32_t stepY = (dstH > 1) ? ((static_cast<uint32_t>(srcH - 1) << 16) / static_cast<uint32_t>(dstH - 1)) : 0;

    for (int y = 0; y < dstH; ++y) {
        uint32_t syFp = static_cast<uint32_t>(y) * stepY;
        int sy0 = static_cast<int>(syFp >> 16);
        int sy1 = (sy0 + 1 < srcH) ? (sy0 + 1) : sy0;
        uint32_t wy = (syFp & 0xFFFF) >> 8;
        uint32_t iwy = 256 - wy;

        const uint8_t* r0 = srcY + static_cast<size_t>(sy0) * srcW;
        const uint8_t* r1 = srcY + static_cast<size_t>(sy1) * srcW;
        uint8_t* out = dstY + static_cast<size_t>(y) * dstW;

        uint32_t sxFp = 0;
        for (int x = 0; x < dstW; ++x, sxFp += stepX) {
            int sx0 = static_cast<int>(sxFp >> 16);
            int sx1 = (sx0 + 1 < srcW) ? (sx0 + 1) : sx0;
            uint32_t wx = (sxFp & 0xFFFF) >> 8;
            uint32_t iwx = 256 - wx;

            uint32_t top = r0[sx0] * iwx + r0[sx1] * wx;
            uint32_t bot = r1[sx0] * iwx + r1[sx1] * wx;
            out[x] = static_cast<uint8_t>((top * iwy + bot * wy + 32768) >> 16);
        }
    }

    const int srcUvW = srcW / 2;
    const int srcUvH = srcH / 2;
    const int dstUvW = dstW / 2;
    const int dstUvH = dstH / 2;
    const uint32_t uvStepX = (dstUvW > 1) ? ((static_cast<uint32_t>(srcUvW - 1) << 16) / static_cast<uint32_t>(dstUvW - 1)) : 0;
    const uint32_t uvStepY = (dstUvH > 1) ? ((static_cast<uint32_t>(srcUvH - 1) << 16) / static_cast<uint32_t>(dstUvH - 1)) : 0;

    for (int y = 0; y < dstUvH; ++y) {
        uint32_t syFp = static_cast<uint32_t>(y) * uvStepY;
        int sy0 = static_cast<int>(syFp >> 16);
        int sy1 = (sy0 + 1 < srcUvH) ? (sy0 + 1) : sy0;
        uint32_t wy = (syFp & 0xFFFF) >> 8;
        uint32_t iwy = 256 - wy;

        const uint8_t* r0 = srcUV + static_cast<size_t>(sy0) * srcW;
        const uint8_t* r1 = srcUV + static_cast<size_t>(sy1) * srcW;
        uint8_t* out = dstUV + static_cast<size_t>(y) * dstW;

        uint32_t sxFp = 0;
        for (int x = 0; x < dstUvW; ++x, sxFp += uvStepX) {
            int sx0 = static_cast<int>(sxFp >> 16);
            int sx1 = (sx0 + 1 < srcUvW) ? (sx0 + 1) : sx0;
            uint32_t wx = (sxFp & 0xFFFF) >> 8;
            uint32_t iwx = 256 - wx;

            int o0 = sx0 * 2;
            int o1 = sx1 * 2;
            uint32_t uTop = r0[o0] * iwx + r0[o1] * wx;
            uint32_t uBot = r1[o0] * iwx + r1[o1] * wx;
            uint32_t vTop = r0[o0 + 1] * iwx + r0[o1 + 1] * wx;
            uint32_t vBot = r1[o0 + 1] * iwx + r1[o1 + 1] * wx;

            out[x * 2]     = static_cast<uint8_t>((uTop * iwy + uBot * wy + 32768) >> 16);
            out[x * 2 + 1] = static_cast<uint8_t>((vTop * iwy + vBot * wy + 32768) >> 16);
        }
    }
}

static inline void ConvertNV12toRGB24(const uint8_t* yPlane, const uint8_t* uvPlane, uint8_t* rgbDst, int width, int height) {
    for (int y = 0; y < height; ++y) {
        const uint8_t* yRow = yPlane + static_cast<size_t>(y) * width;
        const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * width;
        uint8_t* dstRow = rgbDst + static_cast<size_t>(height - 1 - y) * width * 3;

        for (int x = 0; x < width; x += 2) {
            int uVal = static_cast<int>(uvRow[x]) - 128;
            int vVal = static_cast<int>(uvRow[x + 1]) - 128;
            int rCoeff = 409 * vVal + 128;
            int gCoeff = -100 * uVal - 208 * vVal + 128;
            int bCoeff = 516 * uVal + 128;

            int y0 = (static_cast<int>(yRow[x]) - 16) * 298;
            dstRow[x * 3]     = clampU8((y0 + bCoeff) >> 8);
            dstRow[x * 3 + 1] = clampU8((y0 + gCoeff) >> 8);
            dstRow[x * 3 + 2] = clampU8((y0 + rCoeff) >> 8);

            if (x + 1 < width) {
                int y1 = (static_cast<int>(yRow[x + 1]) - 16) * 298;
                dstRow[x * 3 + 3] = clampU8((y1 + bCoeff) >> 8);
                dstRow[x * 3 + 4] = clampU8((y1 + gCoeff) >> 8);
                dstRow[x * 3 + 5] = clampU8((y1 + rCoeff) >> 8);
            }
        }
    }
}

// Bottom-up BGRA/BGRX conversion matching positive biHeight for MEDIASUBTYPE_RGB32
static inline void ConvertNV12toRGB32(const uint8_t* yPlane, const uint8_t* uvPlane, uint8_t* rgb32Dst, int width, int height) {
    if (!yPlane || !uvPlane || !rgb32Dst || width <= 0 || height <= 0) return;
    for (int y = 0; y < height; ++y) {
        const uint8_t* yRow = yPlane + static_cast<size_t>(y) * width;
        const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * width;
        uint8_t* dstRow = rgb32Dst + static_cast<size_t>(height - 1 - y) * width * 4;

        for (int x = 0; x < width; x += 2) {
            int uVal = static_cast<int>(uvRow[x]) - 128;
            int vVal = static_cast<int>(uvRow[x + 1]) - 128;
            int rCoeff = 409 * vVal + 128;
            int gCoeff = -100 * uVal - 208 * vVal + 128;
            int bCoeff = 516 * uVal + 128;

            int y0 = (static_cast<int>(yRow[x]) - 16) * 298;
            dstRow[x * 4]     = clampU8((y0 + bCoeff) >> 8);
            dstRow[x * 4 + 1] = clampU8((y0 + gCoeff) >> 8);
            dstRow[x * 4 + 2] = clampU8((y0 + rCoeff) >> 8);
            dstRow[x * 4 + 3] = 255;

            if (x + 1 < width) {
                int y1 = (static_cast<int>(yRow[x + 1]) - 16) * 298;
                dstRow[x * 4 + 4] = clampU8((y1 + bCoeff) >> 8);
                dstRow[x * 4 + 5] = clampU8((y1 + gCoeff) >> 8);
                dstRow[x * 4 + 6] = clampU8((y1 + rCoeff) >> 8);
                dstRow[x * 4 + 7] = 255;
            }
        }
    }
}
