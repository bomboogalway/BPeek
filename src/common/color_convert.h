#pragma once

#include "image_types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bpeek {

inline uint8_t ClampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline uint8_t ClampFloatToU8(float v) {
    if (!(v == v) || v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

// Reinhard-style gentle filmic tone map + sRGB gamma for 32-bit float HDR channels
inline uint8_t FloatHdrToSrgbU8(float v) {
    if (!(v == v) || v <= 0.0f) return 0;
    // Soft rolloff above 1.0 so bright highlights don't harshly clip
    float mapped = (v <= 1.0f) ? v : (1.0f - 0.15f / (v + 0.15f));
    float srgb = (mapped <= 0.0031308f)
        ? (12.92f * mapped)
        : (1.055f * std::pow(mapped, 1.0f / 2.4f) - 0.055f);
    return ClampFloatToU8(srgb);
}

// Accurate SWOP-like CMYK (0..1 ink amounts) -> sRGB (0..255)
inline void CmykToRgb(float c, float m, float y, float k, uint8_t& r, uint8_t& g, uint8_t& b) {
    c = std::clamp(c, 0.0f, 1.0f);
    m = std::clamp(m, 0.0f, 1.0f);
    y = std::clamp(y, 0.0f, 1.0f);
    k = std::clamp(k, 0.0f, 1.0f);

    // Perceptually balanced CMYK -> RGB approximation (closer to US Web Coated SWOP than naive (1-C)*(1-K))
    float c1 = 1.0f - c;
    float m1 = 1.0f - m;
    float y1 = 1.0f - y;
    float k1 = 1.0f - k;

    float rf = c1 * k1;
    float gf = m1 * k1;
    float bf = y1 * k1;

    // Subtle ink-interaction compensation for richer blues/greens
    rf = std::clamp(rf * (1.0f - 0.06f * m * y), 0.0f, 1.0f);
    gf = std::clamp(gf * (1.0f - 0.05f * c * y), 0.0f, 1.0f);
    bf = std::clamp(bf * (1.0f - 0.08f * c * m), 0.0f, 1.0f);

    r = ClampFloatToU8(rf);
    g = ClampFloatToU8(gf);
    b = ClampFloatToU8(bf);
}

// CIE L*a*b* (L: 0..100, a: -128..127, b: -128..127) -> sRGB (0..255)
inline void LabToRgb(float L, float a, float bVal, uint8_t& r, uint8_t& g, uint8_t& b) {
    float fy = (L + 16.0f) / 116.0f;
    float fx = a / 500.0f + fy;
    float fz = fy - bVal / 200.0f;

    auto finv = [](float t) {
        return (t > 0.20689655f) ? (t * t * t) : ((t - 16.0f / 116.0f) / 7.787037f);
    };

    // D50 reference white (Photoshop Lab uses D50)
    float X = 0.96422f * finv(fx);
    float Y = 1.00000f * finv(fy);
    float Z = 0.82521f * finv(fz);

    // D50 XYZ -> linear sRGB (Bradford adapted)
    float rl =  3.1338561f * X - 1.6168667f * Y - 0.4906146f * Z;
    float gl = -0.9787684f * X + 1.9161415f * Y + 0.0334540f * Z;
    float bl =  0.0719453f * X - 0.2289914f * Y + 1.4052427f * Z;

    auto toSrgb = [](float u) -> uint8_t {
        if (u <= 0.0f) return 0;
        if (u >= 1.0f) return 255;
        float s = (u <= 0.0031308f) ? (12.92f * u) : (1.055f * std::pow(u, 1.0f / 2.4f) - 0.055f);
        return ClampFloatToU8(s);
    };

    r = toSrgb(rl);
    g = toSrgb(gl);
    b = toSrgb(bl);
}

// High-quality area-average downscaler for crisp Explorer thumbnails and preview mipmaps
inline bool DownscaleImageBGRA(const DecodedImage& src, uint32_t maxDim, DecodedImage& dst) {
    if (!src.valid() || maxDim == 0) return false;
    dst.meta = src.meta;
    if (src.width <= maxDim && src.height <= maxDim) {
        dst = src;
        return true;
    }

    double scale = static_cast<double>(maxDim) / static_cast<double>(std::max(src.width, src.height));
    uint32_t dw = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(src.width * scale)));
    uint32_t dh = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(src.height * scale)));

    dst.width = dw;
    dst.height = dh;
    dst.bgra.resize(static_cast<size_t>(dw) * dh * 4);

    const double sxStep = static_cast<double>(src.width) / dw;
    const double syStep = static_cast<double>(src.height) / dh;

    for (uint32_t y = 0; y < dh; ++y) {
        double sy0 = y * syStep;
        double sy1 = std::min<double>(src.height, (y + 1) * syStep);
        uint32_t iy0 = static_cast<uint32_t>(sy0);
        uint32_t iy1 = std::min<uint32_t>(src.height, static_cast<uint32_t>(std::ceil(sy1)));

        for (uint32_t x = 0; x < dw; ++x) {
            double sx0 = x * sxStep;
            double sx1 = std::min<double>(src.width, (x + 1) * sxStep);
            uint32_t ix0 = static_cast<uint32_t>(sx0);
            uint32_t ix1 = std::min<uint32_t>(src.width, static_cast<uint32_t>(std::ceil(sx1)));

            double accB = 0, accG = 0, accR = 0, accA = 0, weightSum = 0;
            for (uint32_t sy = iy0; sy < iy1; ++sy) {
                double wy = std::min<double>(sy + 1.0, sy1) - std::max<double>(sy, sy0);
                if (wy <= 0.0) continue;
                const uint8_t* row = src.bgra.data() + static_cast<size_t>(sy) * src.width * 4;
                for (uint32_t sx = ix0; sx < ix1; ++sx) {
                    double wx = std::min<double>(sx + 1.0, sx1) - std::max<double>(sx, sx0);
                    double w = wx * wy;
                    if (w <= 0.0) continue;
                    const uint8_t* p = row + static_cast<size_t>(sx) * 4;
                    double a = p[3] / 255.0;
                    accB += p[0] * a * w;
                    accG += p[1] * a * w;
                    accR += p[2] * a * w;
                    accA += p[3] * w;
                    weightSum += w;
                }
            }

            uint8_t* out = dst.bgra.data() + (static_cast<size_t>(y) * dw + x) * 4;
            if (weightSum > 0.0) {
                double avgA = accA / weightSum;
                uint8_t a8 = ClampU8(static_cast<int>(std::lround(avgA)));
                if (avgA > 0.5) {
                    double invAlphaW = 255.0 / accA;
                    out[0] = ClampU8(static_cast<int>(std::lround(accB * invAlphaW)));
                    out[1] = ClampU8(static_cast<int>(std::lround(accG * invAlphaW)));
                    out[2] = ClampU8(static_cast<int>(std::lround(accR * invAlphaW)));
                    out[3] = a8;
                } else {
                    out[0] = out[1] = out[2] = out[3] = 0;
                }
            } else {
                out[0] = out[1] = out[2] = out[3] = 0;
            }
        }
    }
    return true;
}

} // namespace bpeek
