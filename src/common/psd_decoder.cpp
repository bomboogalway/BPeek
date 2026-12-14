#include "psd_decoder.h"
#include "color_convert.h"
#include "inflate.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincodec.h>
#endif

namespace bpeek {

#ifdef _WIN32
bool DecodeJpegBufferWIC(const uint8_t* data, size_t len, DecodedImage& out) {
    if (!data || len < 4) return false;
    bool didCoInit = false;
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hrInit)) didCoInit = true;

    IWICImagingFactory* factory = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_IWICImagingFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        if (didCoInit) CoUninitialize();
        return false;
    }

    bool ok = false;
    IWICStream* wicStream = nullptr;
    if (SUCCEEDED(factory->CreateStream(&wicStream)) && wicStream) {
        if (SUCCEEDED(wicStream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(len)))) {
            IWICBitmapDecoder* decoder = nullptr;
            if (SUCCEEDED(factory->CreateDecoderFromStream(
                    wicStream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder) {
                IWICBitmapFrameDecode* frame = nullptr;
                if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                    UINT w = 0, h = 0;
                    if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 32768 && h <= 32768) {
                        IWICFormatConverter* conv = nullptr;
                        if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                            if (SUCCEEDED(conv->Initialize(
                                    frame, GUID_WICPixelFormat32bppBGRA,
                                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                                out.width = w;
                                out.height = h;
                                out.bgra.resize(static_cast<size_t>(w) * h * 4);
                                if (SUCCEEDED(conv->CopyPixels(
                                        nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
                                    ok = true;
                                }
                            }
                            conv->Release();
                        }
                    }
                    frame->Release();
                }
                decoder->Release();
            }
        }
        wicStream->Release();
    }
    factory->Release();
    if (didCoInit) CoUninitialize();
    return ok;
}
#else
bool DecodeJpegBufferWIC(const uint8_t*, size_t, DecodedImage&) { return false; }
#endif

namespace {

inline uint16_t ReadBE16Mem(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

inline uint32_t ReadBE32Mem(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline float ReadBEFloatMem(const uint8_t* p) {
    uint32_t u = ReadBE32Mem(p);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(float));
    return f;
}

const wchar_t* PsdColorModeName(uint16_t mode) {
    switch (mode) {
        case 0: return L"Bitmap";
        case 1: return L"Grayscale";
        case 2: return L"Indexed";
        case 3: return L"RGB";
        case 4: return L"CMYK";
        case 7: return L"Multichannel";
        case 8: return L"Duotone";
        case 9: return L"Lab";
        default: return L"Unknown";
    }
}

const wchar_t* PsdCompressionName(uint16_t comp) {
    switch (comp) {
        case 0: return L"Raw";
        case 1: return L"RLE";
        case 2: return L"ZIP";
        case 3: return L"ZIP+Predict";
        default: return L"Unknown";
    }
}

bool DecodePackBitsRow(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    size_t sp = 0, dp = 0;
    while (sp < srcLen && dp < dstLen) {
        int8_t n = static_cast<int8_t>(src[sp++]);
        if (n >= 0) {
            size_t count = static_cast<size_t>(n) + 1;
            if (sp + count > srcLen) count = srcLen - sp;
            if (dp + count > dstLen) count = dstLen - dp;
            std::memcpy(dst + dp, src + sp, count);
            sp += count;
            dp += count;
        } else if (n != -128) {
            size_t count = static_cast<size_t>(-static_cast<int>(n)) + 1;
            if (sp >= srcLen) break;
            uint8_t val = src[sp++];
            if (dp + count > dstLen) count = dstLen - dp;
            std::memset(dst + dp, val, count);
            dp += count;
        }
    }
    if (dp < dstLen) std::memset(dst + dp, 0, dstLen - dp);
    return true;
}

// Undo Photoshop ZIP-with-prediction (compression == 3) for a single channel plane
void UnpredictPsdPlane(uint8_t* plane, uint32_t width, uint32_t height, uint16_t depth) {
    if (depth == 8) {
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* row = plane + static_cast<size_t>(y) * width;
            for (uint32_t x = 1; x < width; ++x) {
                row[x] = static_cast<uint8_t>(row[x] + row[x - 1]);
            }
        }
    } else if (depth == 16) {
        size_t rowBytes = static_cast<size_t>(width) * 2;
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* row = plane + static_cast<size_t>(y) * rowBytes;
            uint16_t prev = ReadBE16Mem(row);
            for (uint32_t x = 1; x < width; ++x) {
                uint16_t delta = ReadBE16Mem(row + x * 2);
                prev = static_cast<uint16_t>(prev + delta);
                row[x * 2]     = static_cast<uint8_t>(prev >> 8);
                row[x * 2 + 1] = static_cast<uint8_t>(prev & 0xFF);
            }
        }
    } else if (depth == 32) {
        // Photoshop 32-bit ZIP prediction: byte-deinterleaved per row, delta-coded across bytes
        size_t rowBytes = static_cast<size_t>(width) * 4;
        std::vector<uint8_t> tmp(rowBytes);
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* row = plane + static_cast<size_t>(y) * rowBytes;
            for (size_t i = 1; i < rowBytes; ++i) {
                row[i] = static_cast<uint8_t>(row[i] + row[i - 1]);
            }
            for (uint32_t x = 0; x < width; ++x) {
                tmp[x * 4 + 0] = row[x];
                tmp[x * 4 + 1] = row[width + x];
                tmp[x * 4 + 2] = row[width * 2 + x];
                tmp[x * 4 + 3] = row[width * 3 + x];
            }
            std::memcpy(row, tmp.data(), rowBytes);
        }
    }
}

inline uint8_t SampleChannelU8(const uint8_t* plane, size_t idx, uint16_t depth, bool isAlpha = false) {
    if (depth == 8) {
        return plane[idx];
    } else if (depth == 16) {
        uint16_t v = ReadBE16Mem(plane + idx * 2);
        return static_cast<uint8_t>(v >> 8);
    } else if (depth == 32) {
        float f = ReadBEFloatMem(plane + idx * 4);
        return isAlpha ? ClampFloatToU8(f) : FloatHdrToSrgbU8(f);
    }
    return 0;
}

inline float SampleChannelFloat(const uint8_t* plane, size_t idx, uint16_t depth) {
    if (depth == 8) return plane[idx] / 255.0f;
    if (depth == 16) return ReadBE16Mem(plane + idx * 2) / 65535.0f;
    if (depth == 32) return ReadBEFloatMem(plane + idx * 4);
    return 0.0f;
}

// Assemble planar channels into BGRA
bool AssemblePlanesToBGRA(
    const std::vector<std::vector<uint8_t>>& planes,
    uint32_t width, uint32_t height,
    uint16_t colorMode, uint16_t depth,
    const std::vector<uint8_t>& palette,
    bool hasTransparency,
    std::vector<uint8_t>& bgra) {

    const size_t pixelCount = static_cast<size_t>(width) * height;
    bgra.assign(pixelCount * 4, 255);

    if (colorMode == 0 && depth == 1) { // Bitmap
        if (planes.empty()) return false;
        size_t rowBytes = (width + 7) / 8;
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* srcRow = planes[0].data() + static_cast<size_t>(y) * rowBytes;
            uint8_t* dstRow = bgra.data() + static_cast<size_t>(y) * width * 4;
            for (uint32_t x = 0; x < width; ++x) {
                uint8_t bit = (srcRow[x >> 3] >> (7 - (x & 7))) & 1;
                uint8_t v = bit ? 0 : 255; // PSD Bitmap: 1 = black, 0 = white
                dstRow[x * 4 + 0] = v;
                dstRow[x * 4 + 1] = v;
                dstRow[x * 4 + 2] = v;
                dstRow[x * 4 + 3] = 255;
            }
        }
        return true;
    }

    if (colorMode == 2 && depth == 8) { // Indexed
        if (planes.empty() || palette.size() < 768) return false;
        const uint8_t* pR = palette.data();
        const uint8_t* pG = palette.data() + 256;
        const uint8_t* pB = palette.data() + 512;
        for (size_t i = 0; i < pixelCount; ++i) {
            uint8_t idx = planes[0][i];
            bgra[i * 4 + 0] = pB[idx];
            bgra[i * 4 + 1] = pG[idx];
            bgra[i * 4 + 2] = pR[idx];
            bgra[i * 4 + 3] = 255;
        }
        return true;
    }

    if (colorMode == 1 || colorMode == 8) { // Grayscale / Duotone
        if (planes.empty()) return false;
        bool useAlpha = hasTransparency && planes.size() >= 2;
        for (size_t i = 0; i < pixelCount; ++i) {
            uint8_t g = SampleChannelU8(planes[0].data(), i, depth);
            uint8_t a = useAlpha ? SampleChannelU8(planes[1].data(), i, depth, true) : 255;
            bgra[i * 4 + 0] = g;
            bgra[i * 4 + 1] = g;
            bgra[i * 4 + 2] = g;
            bgra[i * 4 + 3] = a;
        }
        return true;
    }

    if (colorMode == 3) { // RGB
        if (planes.size() < 3) return false;
        bool useAlpha = hasTransparency && planes.size() >= 4;
        for (size_t i = 0; i < pixelCount; ++i) {
            uint8_t r = SampleChannelU8(planes[0].data(), i, depth);
            uint8_t g = SampleChannelU8(planes[1].data(), i, depth);
            uint8_t b = SampleChannelU8(planes[2].data(), i, depth);
            uint8_t a = useAlpha ? SampleChannelU8(planes[3].data(), i, depth, true) : 255;
            bgra[i * 4 + 0] = b;
            bgra[i * 4 + 1] = g;
            bgra[i * 4 + 2] = r;
            bgra[i * 4 + 3] = a;
        }
        return true;
    }

    if (colorMode == 4) { // CMYK (Photoshop stores inverted CMYK: 255 = 0% ink, 0 = 100% ink)
        if (planes.size() < 4) return false;
        bool useAlpha = hasTransparency && planes.size() >= 5;
        for (size_t i = 0; i < pixelCount; ++i) {
            float c = 1.0f - SampleChannelFloat(planes[0].data(), i, depth);
            float m = 1.0f - SampleChannelFloat(planes[1].data(), i, depth);
            float y = 1.0f - SampleChannelFloat(planes[2].data(), i, depth);
            float k = 1.0f - SampleChannelFloat(planes[3].data(), i, depth);
            uint8_t r = 0, g = 0, b = 0;
            CmykToRgb(c, m, y, k, r, g, b);
            uint8_t a = useAlpha ? SampleChannelU8(planes[4].data(), i, depth, true) : 255;
            bgra[i * 4 + 0] = b;
            bgra[i * 4 + 1] = g;
            bgra[i * 4 + 2] = r;
            bgra[i * 4 + 3] = a;
        }
        return true;
    }

    if (colorMode == 9) { // Lab
        if (planes.size() < 3) return false;
        bool useAlpha = hasTransparency && planes.size() >= 4;
        for (size_t i = 0; i < pixelCount; ++i) {
            float L = SampleChannelFloat(planes[0].data(), i, depth) * 100.0f;
            float aVal = SampleChannelFloat(planes[1].data(), i, depth) * 255.0f - 128.0f;
            float bVal = SampleChannelFloat(planes[2].data(), i, depth) * 255.0f - 128.0f;
            uint8_t r = 0, g = 0, b = 0;
            LabToRgb(L, aVal, bVal, r, g, b);
            uint8_t a = useAlpha ? SampleChannelU8(planes[3].data(), i, depth, true) : 255;
            bgra[i * 4 + 0] = b;
            bgra[i * 4 + 1] = g;
            bgra[i * 4 + 2] = r;
            bgra[i * 4 + 3] = a;
        }
        return true;
    }

    // Multichannel or fallback: treat up to 3 channels as RGB or 1st as grayscale
    if (!planes.empty()) {
        for (size_t i = 0; i < pixelCount; ++i) {
            uint8_t r = SampleChannelU8(planes[0].data(), i, depth);
            uint8_t g = (planes.size() >= 2) ? SampleChannelU8(planes[1].data(), i, depth) : r;
            uint8_t b = (planes.size() >= 3) ? SampleChannelU8(planes[2].data(), i, depth) : r;
            bgra[i * 4 + 0] = b;
            bgra[i * 4 + 1] = g;
            bgra[i * 4 + 2] = r;
            bgra[i * 4 + 3] = 255;
        }
        return true;
    }
    return false;
}

// Check if composite looks completely blank (e.g. Maximize Compatibility was OFF)
bool LooksBlankComposite(const std::vector<uint8_t>& bgra) {
    if (bgra.size() < 16) return true;
    size_t n = bgra.size() / 4;
    size_t step = std::max<size_t>(1, n / 2048);
    uint8_t b0 = bgra[0], g0 = bgra[1], r0 = bgra[2], a0 = bgra[3];
    for (size_t i = 0; i < n; i += step) {
        if (bgra[i * 4 + 0] != b0 || bgra[i * 4 + 1] != g0 ||
            bgra[i * 4 + 2] != r0 || bgra[i * 4 + 3] != a0) {
            return false;
        }
    }
    return true;
}

struct LayerChannelInfo {
    int16_t id = 0;
    uint64_t dataLength = 0;
};

struct LayerRecord {
    int32_t top = 0, left = 0, bottom = 0, right = 0;
    std::vector<LayerChannelInfo> channels;
    uint8_t opacity = 255;
    bool visible = true;
};

// Fallback layer compositor for PSDs saved without Maximize Compatibility
bool TryCompositeLayers(
    DataSource& src,
    uint64_t layerInfoOffset,
    uint64_t layerInfoLength,
    bool isPsb,
    uint32_t docW, uint32_t docH,
    uint16_t /*colorMode*/, uint16_t depth,
    const std::vector<uint8_t>& /*palette*/,
    DecodedImage& out) {

    if (layerInfoLength < 4 || docW == 0 || docH == 0) return false;
    if (static_cast<uint64_t>(docW) * docH > 64ULL * 1024 * 1024) return false; // safety cap
    if (!src.seek(layerInfoOffset)) return false;

    int16_t rawCount = 0;
    uint16_t uCount = 0;
    if (!src.readBE16(uCount)) return false;
    rawCount = static_cast<int16_t>(uCount);
    int layerCount = rawCount < 0 ? -static_cast<int>(rawCount) : static_cast<int>(rawCount);
    if (layerCount <= 0 || layerCount > 2048) return false;

    std::vector<LayerRecord> layers(layerCount);
    for (int i = 0; i < layerCount; ++i) {
        uint32_t t = 0, l = 0, b = 0, r = 0;
        uint16_t numCh = 0;
        if (!src.readBE32(t) || !src.readBE32(l) || !src.readBE32(b) || !src.readBE32(r) || !src.readBE16(numCh))
            return false;
        layers[i].top = static_cast<int32_t>(t);
        layers[i].left = static_cast<int32_t>(l);
        layers[i].bottom = static_cast<int32_t>(b);
        layers[i].right = static_cast<int32_t>(r);
        if (numCh > 64) return false;
        layers[i].channels.resize(numCh);
        for (uint16_t c = 0; c < numCh; ++c) {
            uint16_t cid = 0;
            if (!src.readBE16(cid)) return false;
            layers[i].channels[c].id = static_cast<int16_t>(cid);
            if (isPsb) {
                if (!src.readBE64(layers[i].channels[c].dataLength)) return false;
            } else {
                uint32_t clen = 0;
                if (!src.readBE32(clen)) return false;
                layers[i].channels[c].dataLength = clen;
            }
        }
        uint8_t sig[4], blend[4], opacity = 255, clipping = 0, flags = 0, filler = 0;
        uint32_t extraLen = 0;
        if (!src.readExact(sig, 4) || !src.readExact(blend, 4) ||
            !src.readU8(opacity) || !src.readU8(clipping) || !src.readU8(flags) || !src.readU8(filler) ||
            !src.readBE32(extraLen)) return false;
        layers[i].opacity = opacity;
        layers[i].visible = ((flags & 0x02) == 0);
        if (!src.skip(extraLen)) return false;
    }

    // Canvas starts transparent
    std::vector<uint8_t> canvas(static_cast<size_t>(docW) * docH * 4, 0);
    bool drewAny = false;

    for (const auto& ly : layers) {
        int32_t lw = ly.right - ly.left;
        int32_t lh = ly.bottom - ly.top;
        bool shouldDecode = ly.visible && ly.opacity > 0 && lw > 0 && lh > 0 &&
                            lw <= 16384 && lh <= 16384;

        std::vector<uint8_t> chR, chG, chB, chA;
        bool haveR = false, haveG = false, haveB = false, haveA = false;

        for (const auto& ch : ly.channels) {
            uint64_t chStart = src.tell();
            uint64_t chEnd = chStart + ch.dataLength;
            if (!shouldDecode || ch.dataLength < 2 || (ch.id < -1 || ch.id > 3)) {
                if (!src.seek(chEnd)) return false;
                continue;
            }

            uint16_t comp = 0;
            if (!src.readBE16(comp)) return false;
            size_t bppBytes = (depth == 16) ? 2 : (depth == 32 ? 4 : 1);
            size_t rowBytes = (depth == 1) ? ((lw + 7) / 8) : (static_cast<size_t>(lw) * bppBytes);
            size_t planeBytes = rowBytes * static_cast<size_t>(lh);
            std::vector<uint8_t> plane(planeBytes, 0);
            bool chOk = false;

            if (comp == 0) {
                size_t toRead = std::min<size_t>(planeBytes, static_cast<size_t>(ch.dataLength - 2));
                chOk = src.readExact(plane.data(), toRead);
            } else if (comp == 1) {
                std::vector<uint32_t> rleLens(lh, 0);
                bool lensOk = true;
                for (int32_t y = 0; y < lh; ++y) {
                    if (isPsb) {
                        if (!src.readBE32(rleLens[y])) { lensOk = false; break; }
                    } else {
                        uint16_t l16 = 0;
                        if (!src.readBE16(l16)) { lensOk = false; break; }
                        rleLens[y] = l16;
                    }
                }
                if (lensOk) {
                    std::vector<uint8_t> rowBuf;
                    chOk = true;
                    for (int32_t y = 0; y < lh; ++y) {
                        rowBuf.resize(rleLens[y]);
                        if (rleLens[y] > 0 && !src.readExact(rowBuf.data(), rleLens[y])) {
                            chOk = false; break;
                        }
                        DecodePackBitsRow(rowBuf.data(), rowBuf.size(), plane.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
                    }
                }
            } else if (comp == 2 || comp == 3) {
                size_t compBytes = static_cast<size_t>(ch.dataLength - 2);
                std::vector<uint8_t> cbuf(compBytes);
                if (src.readExact(cbuf.data(), compBytes)) {
                    std::vector<uint8_t> inflated;
                    if (InflateAuto(cbuf.data(), cbuf.size(), inflated, planeBytes + 1024) && inflated.size() >= planeBytes) {
                        std::memcpy(plane.data(), inflated.data(), planeBytes);
                        if (comp == 3) UnpredictPsdPlane(plane.data(), lw, lh, depth);
                        chOk = true;
                    }
                }
            }

            if (chOk) {
                if (ch.id == 0) { chR = std::move(plane); haveR = true; }
                else if (ch.id == 1) { chG = std::move(plane); haveG = true; }
                else if (ch.id == 2) { chB = std::move(plane); haveB = true; }
                else if (ch.id == -1) { chA = std::move(plane); haveA = true; }
            }
            if (!src.seek(chEnd)) return false;
        }

        if (!shouldDecode || !haveR) continue;
        if (!haveG) chG = chR;
        if (!haveB) chB = chR;

        // Alpha-composite layer onto canvas
        const float layerAlphaScale = ly.opacity / 255.0f;
        for (int32_t y = 0; y < lh; ++y) {
            int32_t dy = ly.top + y;
            if (dy < 0 || dy >= static_cast<int32_t>(docH)) continue;
            for (int32_t x = 0; x < lw; ++x) {
                int32_t dx = ly.left + x;
                if (dx < 0 || dx >= static_cast<int32_t>(docW)) continue;
                size_t si = static_cast<size_t>(y) * lw + x;
                uint8_t sr = SampleChannelU8(chR.data(), si, depth);
                uint8_t sg = SampleChannelU8(chG.data(), si, depth);
                uint8_t sb = SampleChannelU8(chB.data(), si, depth);
                uint8_t sa8 = haveA ? SampleChannelU8(chA.data(), si, depth, true) : 255;
                float sa = (sa8 / 255.0f) * layerAlphaScale;
                if (sa <= 0.0f) continue;

                uint8_t* dp = canvas.data() + (static_cast<size_t>(dy) * docW + dx) * 4;
                float da = dp[3] / 255.0f;
                float outA = sa + da * (1.0f - sa);
                if (outA > 0.0001f) {
                    dp[0] = ClampFloatToU8((sb / 255.0f * sa + dp[0] / 255.0f * da * (1.0f - sa)) / outA);
                    dp[1] = ClampFloatToU8((sg / 255.0f * sa + dp[1] / 255.0f * da * (1.0f - sa)) / outA);
                    dp[2] = ClampFloatToU8((sr / 255.0f * sa + dp[2] / 255.0f * da * (1.0f - sa)) / outA);
                    dp[3] = ClampFloatToU8(outA);
                }
            }
        }
        drewAny = true;
    }

    if (!drewAny) return false;
    out.width = docW;
    out.height = docH;
    out.bgra = std::move(canvas);
    out.meta.usedLayerFallback = true;
    out.meta.hasAlpha = true;
    return true;
}

} // namespace

bool DecodePSD(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    if (!src.seek(0)) return false;

    // 1. File Header (26 bytes)
    uint8_t sig[4];
    uint16_t version = 0;
    uint8_t reserved[6];
    uint16_t channels = 0;
    uint32_t height = 0, width = 0;
    uint16_t depth = 0, colorMode = 0;

    if (!src.readExact(sig, 4) || std::memcmp(sig, "8BPS", 4) != 0) return false;
    if (!src.readBE16(version) || (version != 1 && version != 2)) return false;
    if (!src.readExact(reserved, 6)) return false;
    if (!src.readBE16(channels) || !src.readBE32(height) || !src.readBE32(width) ||
        !src.readBE16(depth) || !src.readBE16(colorMode)) return false;

    const bool isPsb = (version == 2);
    if (width == 0 || height == 0 || channels == 0 || channels > 56) return false;
    if (depth != 1 && depth != 8 && depth != 16 && depth != 32) return false;

    out.meta = ImageMetadata{};
    out.meta.format = isPsb ? ImageFormat::PSB : ImageFormat::PSD;
    out.meta.originalWidth = width;
    out.meta.originalHeight = height;
    out.meta.bitsPerChannel = depth;
    out.meta.channels = channels;
    out.meta.colorMode = PsdColorModeName(colorMode);
    out.meta.fileSizeBytes = src.size();

    // 2. Color Mode Data Section
    uint32_t colorDataLen = 0;
    if (!src.readBE32(colorDataLen)) return false;
    std::vector<uint8_t> palette;
    if (colorDataLen > 0) {
        if (colorMode == 2 && colorDataLen >= 768) {
            palette.resize(768);
            if (!src.readExact(palette.data(), 768)) return false;
            if (colorDataLen > 768 && !src.skip(colorDataLen - 768)) return false;
        } else {
            if (!src.skip(colorDataLen)) return false;
        }
    }

    // 3. Image Resources Section
    uint32_t resourcesLen = 0;
    if (!src.readBE32(resourcesLen)) return false;
    uint64_t resourcesEnd = src.tell() + resourcesLen;

    std::vector<uint8_t> embeddedThumbJpeg;
    uint32_t embThumbW = 0, embThumbH = 0;

    while (src.tell() + 12 <= resourcesEnd) {
        uint8_t resSig[4];
        if (!src.readExact(resSig, 4)) break;
        if (std::memcmp(resSig, "8BIM", 4) != 0 && std::memcmp(resSig, "8B64", 4) != 0) break;

        uint16_t resId = 0;
        if (!src.readBE16(resId)) break;

        // Pascal string name padded to even length
        uint8_t nameLen = 0;
        if (!src.readU8(nameLen)) break;
        uint32_t nameSkip = nameLen + ((nameLen & 1) == 0 ? 1 : 0);
        if (!src.skip(nameSkip)) break;

        uint32_t resSize = 0;
        if (!src.readBE32(resSize)) break;
        uint64_t dataPos = src.tell();
        uint64_t nextPos = dataPos + resSize + (resSize & 1);
        if (nextPos > resourcesEnd + 1) break;

        if (resId == 1005 && resSize >= 16) {
            // ResolutionInfo: hRes (16.16 fixed), hResUnit, widthUnit, vRes (16.16 fixed), vResUnit, heightUnit
            uint32_t hRes = 0, vRes = 0;
            uint16_t hUnit = 0, wUnit = 0, vUnit = 0, htUnit = 0;
            if (src.readBE32(hRes) && src.readBE16(hUnit) && src.readBE16(wUnit) &&
                src.readBE32(vRes) && src.readBE16(vUnit) && src.readBE16(htUnit)) {
                double dx = hRes / 65536.0;
                double dy = vRes / 65536.0;
                if (hUnit == 2) dx *= 2.54; // pixels per cm -> DPI
                if (vUnit == 2) dy *= 2.54;
                if (dx > 1.0 && dx < 100000.0) out.meta.dpiX = dx;
                if (dy > 1.0 && dy < 100000.0) out.meta.dpiY = dy;
            }
        } else if (resId == 1036 && resSize > 28) {
            // Photoshop 5.0+ JPEG Thumbnail Resource
            uint32_t fmt = 0, tw = 0, th = 0, widthBytes = 0, totalSize = 0, compSize = 0;
            uint16_t bpp = 0, planes = 0;
            if (src.readBE32(fmt) && src.readBE32(tw) && src.readBE32(th) &&
                src.readBE32(widthBytes) && src.readBE32(totalSize) && src.readBE32(compSize) &&
                src.readBE16(bpp) && src.readBE16(planes)) {
                if (fmt == 1 && tw > 0 && th > 0) {
                    size_t jpegLen = resSize - 28;
                    embeddedThumbJpeg.resize(jpegLen);
                    if (src.readExact(embeddedThumbJpeg.data(), jpegLen)) {
                        embThumbW = tw;
                        embThumbH = th;
                    } else {
                        embeddedThumbJpeg.clear();
                    }
                }
            }
        }

        if (!src.seek(nextPos)) break;
    }
    if (!src.seek(resourcesEnd)) return false;

    // 4. Layer & Mask Information Section
    uint64_t layerMaskLen = 0;
    if (isPsb) {
        if (!src.readBE64(layerMaskLen)) return false;
    } else {
        uint32_t l32 = 0;
        if (!src.readBE32(l32)) return false;
        layerMaskLen = l32;
    }
    uint64_t layerMaskStart = src.tell();
    uint64_t layerMaskEnd = layerMaskStart + layerMaskLen;

    bool mergedHasTransparency = false;
    uint64_t layerInfoOffset = 0;
    uint64_t layerInfoLength = 0;

    if (layerMaskLen >= (isPsb ? 10u : 6u)) {
        if (isPsb) {
            src.readBE64(layerInfoLength);
        } else {
            uint32_t l32 = 0;
            if (src.readBE32(l32)) layerInfoLength = l32;
        }
        layerInfoOffset = src.tell();
        if (layerInfoLength >= 2) {
            uint16_t rawCnt = 0;
            if (src.readBE16(rawCnt)) {
                int16_t sc = static_cast<int16_t>(rawCnt);
                if (sc < 0) {
                    mergedHasTransparency = true;
                    out.meta.layerCount = static_cast<uint32_t>(-sc);
                } else {
                    out.meta.layerCount = static_cast<uint32_t>(sc);
                }
            }
        }
    }

    // Fast path for small Explorer thumbnails when embedded JPEG thumbnail is sufficiently large
    if (opts.preferEmbeddedThumb && !embeddedThumbJpeg.empty() && opts.maxDimension > 0) {
        uint32_t embMax = std::max(embThumbW, embThumbH);
        if (embMax >= opts.maxDimension || embMax >= 128) {
            DecodedImage thumb;
            if (DecodeJpegBufferWIC(embeddedThumbJpeg.data(), embeddedThumbJpeg.size(), thumb)) {
                thumb.meta = out.meta;
                thumb.meta.usedEmbeddedThumb = true;
                if (thumb.width > opts.maxDimension || thumb.height > opts.maxDimension) {
                    DownscaleImageBGRA(thumb, opts.maxDimension, out);
                } else {
                    out = std::move(thumb);
                }
                return true;
            }
        }
    }

    if (!src.seek(layerMaskEnd)) return false;

    // 5. Image Data Section (Composite)
    // Determine if we have enough channels for transparency
    bool hasAlpha = mergedHasTransparency;
    if (!hasAlpha) {
        if ((colorMode == 3 && channels >= 4) ||
            (colorMode == 1 && channels >= 2) ||
            (colorMode == 4 && channels >= 5) ||
            (colorMode == 9 && channels >= 4)) {
            // Note: extra channels in PSD could be spot channels when layerCount >= 0,
            // only treat as transparency if mergedHasTransparency is true.
        }
    }
    out.meta.hasAlpha = hasAlpha;

    uint16_t compression = 0;
    bool compositeDecoded = false;

    // Safety memory limit for huge PSB files: if full composite plane set exceeds 384 MB, fall back to embedded thumb
    uint16_t neededChannels = channels;
    if (colorMode == 3) neededChannels = std::min<uint16_t>(channels, hasAlpha ? 4 : 3);
    else if (colorMode == 1 || colorMode == 8) neededChannels = std::min<uint16_t>(channels, hasAlpha ? 2 : 1);
    else if (colorMode == 4) neededChannels = std::min<uint16_t>(channels, hasAlpha ? 5 : 4);
    else if (colorMode == 9) neededChannels = std::min<uint16_t>(channels, hasAlpha ? 4 : 3);
    else if (colorMode == 0 || colorMode == 2) neededChannels = 1;
    else neededChannels = std::min<uint16_t>(channels, 4);

    size_t rowBytes = (depth == 1)
        ? ((static_cast<size_t>(width) + 7) / 8)
        : (static_cast<size_t>(width) * (depth / 8));
    uint64_t planeBytes64 = static_cast<uint64_t>(rowBytes) * height;
    uint64_t totalMem64 = planeBytes64 * neededChannels;

    if (totalMem64 <= 384ULL * 1024 * 1024 && src.readBE16(compression)) {
        out.meta.compression = PsdCompressionName(compression);
        size_t planeBytes = static_cast<size_t>(planeBytes64);
        std::vector<std::vector<uint8_t>> planes(neededChannels);

        if (compression == 0) { // Raw
            compositeDecoded = true;
            for (uint16_t c = 0; c < neededChannels; ++c) {
                planes[c].resize(planeBytes);
                if (!src.readExact(planes[c].data(), planeBytes)) {
                    compositeDecoded = false;
                    break;
                }
            }
        } else if (compression == 1) { // PackBits RLE
            uint64_t totalRows = static_cast<uint64_t>(channels) * height;
            if (totalRows <= 4000000ULL) {
                std::vector<uint32_t> rowLens(static_cast<size_t>(totalRows), 0);
                bool lensOk = true;
                for (size_t i = 0; i < rowLens.size(); ++i) {
                    if (isPsb) {
                        if (!src.readBE32(rowLens[i])) { lensOk = false; break; }
                    } else {
                        uint16_t l16 = 0;
                        if (!src.readBE16(l16)) { lensOk = false; break; }
                        rowLens[i] = l16;
                    }
                }
                if (lensOk) {
                    compositeDecoded = true;
                    std::vector<uint8_t> rleBuf;
                    for (uint16_t c = 0; c < neededChannels && compositeDecoded; ++c) {
                        planes[c].resize(planeBytes);
                        for (uint32_t y = 0; y < height; ++y) {
                            uint32_t rl = rowLens[static_cast<size_t>(c) * height + y];
                            rleBuf.resize(rl);
                            if (rl > 0 && !src.readExact(rleBuf.data(), rl)) {
                                compositeDecoded = false;
                                break;
                            }
                            DecodePackBitsRow(
                                rleBuf.data(), rleBuf.size(),
                                planes[c].data() + static_cast<size_t>(y) * rowBytes, rowBytes);
                        }
                    }
                }
            }
        } else if (compression == 2 || compression == 3) { // ZIP / ZIP+Prediction
            uint64_t rem = src.size() - src.tell();
            if (rem > 0 && rem <= 256ULL * 1024 * 1024) {
                std::vector<uint8_t> compData(static_cast<size_t>(rem));
                if (src.readExact(compData.data(), compData.size())) {
                    std::vector<uint8_t> inflated;
                    uint64_t expectedAll = planeBytes64 * channels;
                    if (InflateAuto(compData.data(), compData.size(), inflated, static_cast<size_t>(std::min<uint64_t>(expectedAll + 4096, 512ULL * 1024 * 1024))) &&
                        inflated.size() >= planeBytes * neededChannels) {
                        compositeDecoded = true;
                        for (uint16_t c = 0; c < neededChannels; ++c) {
                            planes[c].assign(
                                inflated.data() + c * planeBytes,
                                inflated.data() + (c + 1) * planeBytes);
                            if (compression == 3) {
                                UnpredictPsdPlane(planes[c].data(), width, height, depth);
                            }
                        }
                    }
                }
            }
        }

        if (compositeDecoded) {
            DecodedImage full;
            full.width = width;
            full.height = height;
            full.meta = out.meta;
            if (AssemblePlanesToBGRA(planes, width, height, colorMode, depth, palette, hasAlpha, full.bgra)) {
                // If composite looks blank and we have layers, try layer fallback!
                if (LooksBlankComposite(full.bgra) && out.meta.layerCount > 0 && layerInfoLength > 4) {
                    DecodedImage layerImg;
                    layerImg.meta = out.meta;
                    if (TryCompositeLayers(src, layerInfoOffset, layerInfoLength, isPsb, width, height, colorMode, depth, palette, layerImg)) {
                        full = std::move(layerImg);
                    }
                }

                if (opts.maxDimension > 0 && (full.width > opts.maxDimension || full.height > opts.maxDimension)) {
                    return DownscaleImageBGRA(full, opts.maxDimension, out);
                }
                out = std::move(full);
                return true;
            }
        }
    }

    // Fallback 1: Layer compositor
    if (out.meta.layerCount > 0 && layerInfoLength > 4) {
        DecodedImage layerImg;
        layerImg.meta = out.meta;
        if (TryCompositeLayers(src, layerInfoOffset, layerInfoLength, isPsb, width, height, colorMode, depth, palette, layerImg)) {
            if (opts.maxDimension > 0 && (layerImg.width > opts.maxDimension || layerImg.height > opts.maxDimension)) {
                return DownscaleImageBGRA(layerImg, opts.maxDimension, out);
            }
            out = std::move(layerImg);
            return true;
        }
    }

    // Fallback 2: Embedded JPEG thumbnail (great for gigantic multi-GB PSB files)
    if (!embeddedThumbJpeg.empty()) {
        DecodedImage thumb;
        if (DecodeJpegBufferWIC(embeddedThumbJpeg.data(), embeddedThumbJpeg.size(), thumb)) {
            thumb.meta = out.meta;
            thumb.meta.usedEmbeddedThumb = true;
            out = std::move(thumb);
            return true;
        }
    }

    return false;
}

} // namespace bpeek
