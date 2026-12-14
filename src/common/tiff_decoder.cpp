#include "tiff_decoder.h"
#include "color_convert.h"
#include "inflate.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincodec.h>
#endif

namespace bpeek {
namespace {

const wchar_t* TiffCompressionName(uint32_t c) {
    switch (c) {
        case 1: return L"Uncompressed";
        case 2: return L"CCITT RLE";
        case 3: return L"CCITT G3";
        case 4: return L"CCITT G4";
        case 5: return L"LZW";
        case 6: case 7: return L"JPEG";
        case 8: case 32946: return L"Deflate";
        case 32773: return L"PackBits";
        default: return L"Compressed";
    }
}

const wchar_t* TiffColorModeName(uint32_t photo, uint32_t spp) {
    switch (photo) {
        case 0: case 1: return (spp >= 2) ? L"Grayscale+A" : L"Grayscale";
        case 2: return (spp >= 4) ? L"RGBA" : L"RGB";
        case 3: return L"Indexed";
        case 5: return (spp >= 5) ? L"CMYK+A" : L"CMYK";
        case 6: return L"YCbCr";
        case 8: case 9: return L"Lab";
        default: return L"RGB";
    }
}

bool DecodePackBits(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    size_t sp = 0, dp = 0;
    while (sp < srcLen && dp < dstLen) {
        int8_t n = static_cast<int8_t>(src[sp++]);
        if (n >= 0) {
            size_t cnt = static_cast<size_t>(n) + 1;
            if (sp + cnt > srcLen) cnt = srcLen - sp;
            if (dp + cnt > dstLen) cnt = dstLen - dp;
            std::memcpy(dst + dp, src + sp, cnt);
            sp += cnt;
            dp += cnt;
        } else if (n != -128) {
            size_t cnt = static_cast<size_t>(-static_cast<int>(n)) + 1;
            if (sp >= srcLen) break;
            uint8_t val = src[sp++];
            if (dp + cnt > dstLen) cnt = dstLen - dp;
            std::memset(dst + dp, val, cnt);
            dp += cnt;
        }
    }
    if (dp < dstLen) std::memset(dst + dp, 0, dstLen - dp);
    return true;
}

// Standard TIFF MSB-first LZW decoder (clear=256, EOI=257, early-change)
bool DecodeTiffLZW(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t expectedSize) {
    if (!src || srcLen == 0) return false;
    out.clear();
    out.reserve(expectedSize);

    size_t bitPos = 0;
    const size_t totalBits = srcLen * 8;
    auto readCode = [&](int width, uint32_t& code) -> bool {
        if (bitPos + width > totalBits) return false;
        uint32_t v = 0;
        for (int i = 0; i < width; ++i) {
            size_t bp = bitPos + i;
            uint8_t bit = (src[bp >> 3] >> (7 - (bp & 7))) & 1;
            v = (v << 1) | bit;
        }
        bitPos += width;
        code = v;
        return true;
    };

    struct Entry { int32_t prefix; uint8_t suffix; uint8_t first; };
    std::vector<Entry> table(4096);
    auto resetTable = [&]() {
        for (int i = 0; i < 256; ++i) {
            table[i] = {-1, static_cast<uint8_t>(i), static_cast<uint8_t>(i)};
        }
    };

    resetTable();
    int codeSize = 9;
    int nextCode = 258;
    int32_t oldCode = -1;
    std::vector<uint8_t> stack;
    stack.reserve(4096);

    uint32_t code = 0;
    while (readCode(codeSize, code)) {
        if (code == 257) break; // EOI
        if (code == 256) {      // Clear
            resetTable();
            codeSize = 9;
            nextCode = 258;
            oldCode = -1;
            continue;
        }

        stack.clear();
        if (static_cast<int>(code) < nextCode) {
            int32_t cur = static_cast<int32_t>(code);
            while (cur >= 0 && stack.size() < 4096) {
                stack.push_back(table[cur].suffix);
                cur = table[cur].prefix;
            }
            for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
                if (out.size() < expectedSize) out.push_back(*it);
            }
            if (oldCode >= 0 && nextCode < 4096) {
                table[nextCode] = {oldCode, table[code].first, table[oldCode].first};
                nextCode++;
            }
        } else if (static_cast<int>(code) == nextCode && oldCode >= 0 && nextCode < 4096) {
            uint8_t firstChar = table[oldCode].first;
            table[nextCode] = {oldCode, firstChar, firstChar};
            nextCode++;
            int32_t cur = static_cast<int32_t>(code);
            while (cur >= 0 && stack.size() < 4096) {
                stack.push_back(table[cur].suffix);
                cur = table[cur].prefix;
            }
            for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
                if (out.size() < expectedSize) out.push_back(*it);
            }
        } else {
            return false;
        }

        oldCode = static_cast<int32_t>(code);
        // TIFF LZW uses early-change (bump codeSize one code earlier than GIF)
        if (nextCode == 511) codeSize = 10;
        else if (nextCode == 1023) codeSize = 11;
        else if (nextCode == 2047) codeSize = 12;

        if (out.size() >= expectedSize) break;
    }

    if (out.size() < expectedSize) out.resize(expectedSize, 0);
    return true;
}

struct TiffIFD {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t compression = 1;
    uint32_t photometric = 2;
    uint32_t samplesPerPixel = 1;
    uint32_t planarConfig = 1;
    uint32_t predictor = 1;
    uint32_t rowsPerStrip = 0;
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    uint32_t sampleFormat = 1; // 1=uint, 2=int, 3=float
    uint32_t resolutionUnit = 2; // 2=inch, 3=cm
    double xResolution = 0.0;
    double yResolution = 0.0;
    std::vector<uint16_t> bitsPerSample;
    std::vector<uint16_t> extraSamples;
    std::vector<uint64_t> stripOffsets;
    std::vector<uint64_t> stripByteCounts;
    std::vector<uint64_t> tileOffsets;
    std::vector<uint64_t> tileByteCounts;
    std::vector<uint16_t> colorMap;
};

size_t TiffTypeSize(uint16_t type) {
    switch (type) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: case 13: return 4;
        case 5: case 10: case 12: case 16: case 17: case 18: return 8;
        default: return 0;
    }
}

bool ReadTiffTagValuesU64(
    DataSource& src, bool be, bool isBig,
    uint16_t type, uint64_t count, const uint8_t* inlineBytes, uint64_t valueOffset,
    std::vector<uint64_t>& out) {

    size_t elemSize = TiffTypeSize(type);
    if (elemSize == 0 || count == 0 || count > 1000000ULL) return false;
    size_t inlineLimit = isBig ? 8 : 4;
    uint64_t totalBytes = count * elemSize;

    std::vector<uint8_t> buf;
    const uint8_t* ptr = nullptr;
    if (totalBytes <= inlineLimit) {
        ptr = inlineBytes;
    } else {
        uint64_t saved = src.tell();
        if (!src.seek(valueOffset)) return false;
        buf.resize(static_cast<size_t>(totalBytes));
        bool ok = src.readExact(buf.data(), buf.size());
        src.seek(saved);
        if (!ok) return false;
        ptr = buf.data();
    }

    auto r16 = [&](const uint8_t* p) -> uint16_t {
        return be ? static_cast<uint16_t>((p[0] << 8) | p[1]) : static_cast<uint16_t>(p[0] | (p[1] << 8));
    };
    auto r32 = [&](const uint8_t* p) -> uint32_t {
        return be ? ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3])
                  : (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24));
    };
    auto r64 = [&](const uint8_t* p) -> uint64_t {
        if (be) return (uint64_t(r32(p)) << 32) | r32(p + 4);
        return (uint64_t(r32(p + 4)) << 32) | r32(p);
    };

    out.resize(static_cast<size_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = ptr + i * elemSize;
        if (type == 1 || type == 6 || type == 7) out[i] = p[0];
        else if (type == 3 || type == 8) out[i] = r16(p);
        else if (type == 4 || type == 9 || type == 13) out[i] = r32(p);
        else if (type == 16 || type == 17 || type == 18) out[i] = r64(p);
        else if (type == 5 || type == 10) {
            uint32_t num = r32(p), den = r32(p + 4);
            out[i] = (den != 0) ? (num / den) : 0;
        } else {
            out[i] = 0;
        }
    }
    return true;
}

bool ReadTiffRational(DataSource& src, bool be, uint64_t offset, double& outVal) {
    uint64_t saved = src.tell();
    if (!src.seek(offset)) return false;
    uint32_t num = 0, den = 0;
    bool ok = src.readU32(be, num) && src.readU32(be, den);
    src.seek(saved);
    if (!ok || den == 0) return false;
    outVal = static_cast<double>(num) / static_cast<double>(den);
    return true;
}

bool ParseTiffIFD(DataSource& src, bool be, bool isBig, uint64_t offset, TiffIFD& ifd, uint64_t& nextIfdOffset) {
    if (!src.seek(offset)) return false;
    uint64_t entryCount = 0;
    if (isBig) {
        if (!src.readU64(be, entryCount)) return false;
    } else {
        uint16_t c16 = 0;
        if (!src.readU16(be, c16)) return false;
        entryCount = c16;
    }
    if (entryCount > 4096) return false;

    for (uint64_t i = 0; i < entryCount; ++i) {
        uint16_t tag = 0, type = 0;
        uint64_t count = 0;
        uint8_t inlineBytes[8] = {};
        uint64_t valOffset = 0;

        if (!src.readU16(be, tag) || !src.readU16(be, type)) return false;
        if (isBig) {
            if (!src.readU64(be, count) || !src.readExact(inlineBytes, 8)) return false;
            valOffset = be
                ? ((uint64_t(inlineBytes[0]) << 56) | (uint64_t(inlineBytes[1]) << 48) |
                   (uint64_t(inlineBytes[2]) << 40) | (uint64_t(inlineBytes[3]) << 32) |
                   (uint64_t(inlineBytes[4]) << 24) | (uint64_t(inlineBytes[5]) << 16) |
                   (uint64_t(inlineBytes[6]) << 8)  | inlineBytes[7])
                : (uint64_t(inlineBytes[0]) | (uint64_t(inlineBytes[1]) << 8) |
                   (uint64_t(inlineBytes[2]) << 16) | (uint64_t(inlineBytes[3]) << 24) |
                   (uint64_t(inlineBytes[4]) << 32) | (uint64_t(inlineBytes[5]) << 40) |
                   (uint64_t(inlineBytes[6]) << 48) | (uint64_t(inlineBytes[7]) << 56));
        } else {
            uint32_t c32 = 0;
            if (!src.readU32(be, c32) || !src.readExact(inlineBytes, 4)) return false;
            count = c32;
            valOffset = be
                ? ((uint32_t(inlineBytes[0]) << 24) | (uint32_t(inlineBytes[1]) << 16) |
                   (uint32_t(inlineBytes[2]) << 8)  | inlineBytes[3])
                : (uint32_t(inlineBytes[0]) | (uint32_t(inlineBytes[1]) << 8) |
                   (uint32_t(inlineBytes[2]) << 16) | (uint32_t(inlineBytes[3]) << 24));
        }

        std::vector<uint64_t> vals;
        auto getFirst = [&]() -> uint64_t {
            if (ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, vals) && !vals.empty())
                return vals[0];
            return 0;
        };

        switch (tag) {
            case 256: ifd.width = static_cast<uint32_t>(getFirst()); break;
            case 257: ifd.height = static_cast<uint32_t>(getFirst()); break;
            case 258: // BitsPerSample
                if (ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, vals)) {
                    ifd.bitsPerSample.clear();
                    for (auto v : vals) ifd.bitsPerSample.push_back(static_cast<uint16_t>(v));
                }
                break;
            case 259: ifd.compression = static_cast<uint32_t>(getFirst()); break;
            case 262: ifd.photometric = static_cast<uint32_t>(getFirst()); break;
            case 273: // StripOffsets
                ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, ifd.stripOffsets);
                break;
            case 277: ifd.samplesPerPixel = static_cast<uint32_t>(getFirst()); break;
            case 278: ifd.rowsPerStrip = static_cast<uint32_t>(getFirst()); break;
            case 279: // StripByteCounts
                ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, ifd.stripByteCounts);
                break;
            case 282: // XResolution
                if (type == 5) ReadTiffRational(src, be, valOffset, ifd.xResolution);
                break;
            case 283: // YResolution
                if (type == 5) ReadTiffRational(src, be, valOffset, ifd.yResolution);
                break;
            case 284: ifd.planarConfig = static_cast<uint32_t>(getFirst()); break;
            case 296: ifd.resolutionUnit = static_cast<uint32_t>(getFirst()); break;
            case 317: ifd.predictor = static_cast<uint32_t>(getFirst()); break;
            case 320: // ColorMap
                if (ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, vals)) {
                    ifd.colorMap.clear();
                    for (auto v : vals) ifd.colorMap.push_back(static_cast<uint16_t>(v));
                }
                break;
            case 322: ifd.tileWidth = static_cast<uint32_t>(getFirst()); break;
            case 323: ifd.tileHeight = static_cast<uint32_t>(getFirst()); break;
            case 324:
                ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, ifd.tileOffsets);
                break;
            case 325:
                ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, ifd.tileByteCounts);
                break;
            case 338: // ExtraSamples
                if (ReadTiffTagValuesU64(src, be, isBig, type, count, inlineBytes, valOffset, vals)) {
                    ifd.extraSamples.clear();
                    for (auto v : vals) ifd.extraSamples.push_back(static_cast<uint16_t>(v));
                }
                break;
            case 339: ifd.sampleFormat = static_cast<uint32_t>(getFirst()); break;
            default: break;
        }
    }

    if (isBig) {
        if (!src.readU64(be, nextIfdOffset)) nextIfdOffset = 0;
    } else {
        uint32_t n32 = 0;
        if (!src.readU32(be, n32)) nextIfdOffset = 0;
        else nextIfdOffset = n32;
    }
    return true;
}

void UndoHorizontalPredictor(uint8_t* data, uint32_t width, uint32_t height, uint32_t spp, uint16_t bps, bool be) {
    if (bps == 8) {
        size_t rowBytes = static_cast<size_t>(width) * spp;
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* row = data + static_cast<size_t>(y) * rowBytes;
            for (size_t x = spp; x < rowBytes; ++x) {
                row[x] = static_cast<uint8_t>(row[x] + row[x - spp]);
            }
        }
    } else if (bps == 16) {
        size_t rowSamples = static_cast<size_t>(width) * spp;
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* row = data + static_cast<size_t>(y) * rowSamples * 2;
            for (size_t i = spp; i < rowSamples; ++i) {
                auto rd = [&](size_t idx) -> uint16_t {
                    uint8_t* p = row + idx * 2;
                    return be ? static_cast<uint16_t>((p[0] << 8) | p[1]) : static_cast<uint16_t>(p[0] | (p[1] << 8));
                };
                uint16_t sum = static_cast<uint16_t>(rd(i) + rd(i - spp));
                uint8_t* p = row + i * 2;
                if (be) { p[0] = static_cast<uint8_t>(sum >> 8); p[1] = static_cast<uint8_t>(sum & 0xFF); }
                else    { p[0] = static_cast<uint8_t>(sum & 0xFF); p[1] = static_cast<uint8_t>(sum >> 8); }
            }
        }
    }
}

bool DecompressChunk(uint32_t compression, const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t expectedBytes) {
    if (compression == 1) {
        out.assign(expectedBytes, 0);
        std::memcpy(out.data(), src, std::min(srcLen, expectedBytes));
        return true;
    }
    if (compression == 32773) {
        out.assign(expectedBytes, 0);
        return DecodePackBits(src, srcLen, out.data(), expectedBytes);
    }
    if (compression == 5) {
        return DecodeTiffLZW(src, srcLen, out, expectedBytes);
    }
    if (compression == 8 || compression == 32946) {
        out.clear();
        if (!InflateAuto(src, srcLen, out, expectedBytes + 65536)) return false;
        if (out.size() < expectedBytes) out.resize(expectedBytes, 0);
        return true;
    }
    return false;
}

#ifdef _WIN32
bool DecodeTiffViaWIC(DataSource& src, uint32_t pageIndex, DecodedImage& out) {
    if (src.size() > 256ULL * 1024 * 1024) return false;
    if (!src.seek(0)) return false;
    std::vector<uint8_t> raw(static_cast<size_t>(src.size()));
    if (!src.readExact(raw.data(), raw.size())) return false;

    bool didCoInit = false;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) didCoInit = true;

    IWICImagingFactory* factory = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IWICImagingFactory, reinterpret_cast<void**>(&factory))) && factory) {
        IWICStream* wicStream = nullptr;
        if (SUCCEEDED(factory->CreateStream(&wicStream)) && wicStream) {
            if (SUCCEEDED(wicStream->InitializeFromMemory(raw.data(), static_cast<DWORD>(raw.size())))) {
                IWICBitmapDecoder* decoder = nullptr;
                if (SUCCEEDED(factory->CreateDecoderFromStream(
                        wicStream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder) {
                    UINT frameCount = 0;
                    decoder->GetFrameCount(&frameCount);
                    if (frameCount > 0) {
                        uint32_t idx = std::min<uint32_t>(pageIndex, frameCount - 1);
                        IWICBitmapFrameDecode* frame = nullptr;
                        if (SUCCEEDED(decoder->GetFrame(idx, &frame)) && frame) {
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
                                            out.meta.pageCount = frameCount;
                                            out.meta.currentPage = idx;
                                            ok = true;
                                        }
                                    }
                                    conv->Release();
                                }
                            }
                            frame->Release();
                        }
                    }
                    decoder->Release();
                }
            }
            wicStream->Release();
        }
        factory->Release();
    }
    if (didCoInit) CoUninitialize();
    return ok;
}
#endif

} // namespace

bool DecodeTIFF(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    if (!src.seek(0)) return false;

    uint8_t hdr[4];
    if (!src.readExact(hdr, 4)) return false;
    bool be = false;
    if (hdr[0] == 'I' && hdr[1] == 'I') be = false;
    else if (hdr[0] == 'M' && hdr[1] == 'M') be = true;
    else return false;

    uint16_t magic = be ? static_cast<uint16_t>((hdr[2] << 8) | hdr[3])
                        : static_cast<uint16_t>(hdr[2] | (hdr[3] << 8));
    bool isBig = false;
    uint64_t firstIfd = 0;
    if (magic == 42) {
        uint32_t o32 = 0;
        if (!src.readU32(be, o32)) return false;
        firstIfd = o32;
    } else if (magic == 43) {
        isBig = true;
        uint16_t offSize = 0, zero = 0;
        if (!src.readU16(be, offSize) || !src.readU16(be, zero) || offSize != 8 || zero != 0) return false;
        if (!src.readU64(be, firstIfd)) return false;
    } else {
        return false;
    }

    // Enumerate all IFD pages
    std::vector<TiffIFD> pages;
    uint64_t curOff = firstIfd;
    while (curOff != 0 && pages.size() < 256) {
        TiffIFD ifd;
        uint64_t nextOff = 0;
        if (!ParseTiffIFD(src, be, isBig, curOff, ifd, nextOff)) break;
        if (ifd.width > 0 && ifd.height > 0) {
            pages.push_back(std::move(ifd));
        }
        if (nextOff == curOff) break;
        curOff = nextOff;
    }
    if (pages.empty()) return false;

    uint32_t pageIdx = std::min<uint32_t>(opts.pageIndex, static_cast<uint32_t>(pages.size() - 1));
    const TiffIFD& ifd = pages[pageIdx];

    uint16_t bps = ifd.bitsPerSample.empty() ? 8 : ifd.bitsPerSample[0];
    uint32_t spp = std::max<uint32_t>(1, ifd.samplesPerPixel);

    out.meta = ImageMetadata{};
    out.meta.format = isBig ? ImageFormat::BigTIFF : ImageFormat::TIFF;
    out.meta.originalWidth = ifd.width;
    out.meta.originalHeight = ifd.height;
    out.meta.bitsPerChannel = bps;
    out.meta.channels = static_cast<uint16_t>(spp);
    out.meta.colorMode = TiffColorModeName(ifd.photometric, spp);
    out.meta.compression = TiffCompressionName(ifd.compression);
    out.meta.pageCount = static_cast<uint32_t>(pages.size());
    out.meta.currentPage = pageIdx;
    out.meta.fileSizeBytes = src.size();

    if (ifd.xResolution > 0.0) {
        out.meta.dpiX = (ifd.resolutionUnit == 3) ? (ifd.xResolution * 2.54) : ifd.xResolution;
    }
    if (ifd.yResolution > 0.0) {
        out.meta.dpiY = (ifd.resolutionUnit == 3) ? (ifd.yResolution * 2.54) : ifd.yResolution;
    }

    bool nativeSupported =
        (ifd.compression == 1 || ifd.compression == 5 || ifd.compression == 8 ||
         ifd.compression == 32946 || ifd.compression == 32773) &&
        (bps == 1 || bps == 8 || bps == 16 || bps == 32) &&
        (ifd.photometric == 0 || ifd.photometric == 1 || ifd.photometric == 2 ||
         ifd.photometric == 3 || ifd.photometric == 5 || ifd.photometric == 8) &&
        (ifd.planarConfig == 1 || ifd.planarConfig == 2) &&
        (static_cast<uint64_t>(ifd.width) * ifd.height <= 64ULL * 1024 * 1024);

    if (!nativeSupported) {
#ifdef _WIN32
        DecodedImage wicImg;
        wicImg.meta = out.meta;
        if (DecodeTiffViaWIC(src, pageIdx, wicImg)) {
            if (opts.maxDimension > 0 && (wicImg.width > opts.maxDimension || wicImg.height > opts.maxDimension)) {
                return DownscaleImageBGRA(wicImg, opts.maxDimension, out);
            }
            out = std::move(wicImg);
            return true;
        }
#endif
        return false;
    }

    const uint32_t W = ifd.width;
    const uint32_t H = ifd.height;
    const bool isTiled = !ifd.tileOffsets.empty() && ifd.tileWidth > 0 && ifd.tileHeight > 0;
    const bool isPlanar = (ifd.planarConfig == 2 && spp > 1);
    const size_t bytesPerSample = (bps == 1) ? 1 : (bps / 8);

    // Decode into chunky buffer: [H][W][spp] (or 1-bit packed per row if bps == 1)
    size_t rowBytesFull = (bps == 1)
        ? ((static_cast<size_t>(W) * spp + 7) / 8)
        : (static_cast<size_t>(W) * spp * bytesPerSample);
    std::vector<uint8_t> rawImage(rowBytesFull * H, 0);

    if (!isTiled) {
        uint32_t rps = (ifd.rowsPerStrip > 0 && ifd.rowsPerStrip < H) ? ifd.rowsPerStrip : H;
        uint32_t stripsPerPlane = (H + rps - 1) / rps;
        if (ifd.stripOffsets.size() < stripsPerPlane) return false;

        if (!isPlanar) {
            for (uint32_t s = 0; s < stripsPerPlane; ++s) {
                uint32_t y0 = s * rps;
                uint32_t rows = std::min<uint32_t>(rps, H - y0);
                uint64_t off = ifd.stripOffsets[s];
                uint64_t bc = (s < ifd.stripByteCounts.size()) ? ifd.stripByteCounts[s] : (rowBytesFull * rows);
                if (bc == 0 || off + bc > src.size()) continue;
                std::vector<uint8_t> comp(static_cast<size_t>(bc));
                if (!src.seek(off) || !src.readExact(comp.data(), comp.size())) return false;
                std::vector<uint8_t> dec;
                size_t expBytes = rowBytesFull * rows;
                if (!DecompressChunk(ifd.compression, comp.data(), comp.size(), dec, expBytes)) return false;
                if (ifd.predictor == 2 && (bps == 8 || bps == 16)) {
                    UndoHorizontalPredictor(dec.data(), W, rows, spp, bps, be);
                }
                std::memcpy(rawImage.data() + static_cast<size_t>(y0) * rowBytesFull, dec.data(), expBytes);
            }
        } else {
            // Planar strips
            size_t planeRowBytes = static_cast<size_t>(W) * bytesPerSample;
            for (uint32_t p = 0; p < spp; ++p) {
                for (uint32_t s = 0; s < stripsPerPlane; ++s) {
                    size_t idx = static_cast<size_t>(p) * stripsPerPlane + s;
                    if (idx >= ifd.stripOffsets.size()) break;
                    uint32_t y0 = s * rps;
                    uint32_t rows = std::min<uint32_t>(rps, H - y0);
                    uint64_t off = ifd.stripOffsets[idx];
                    uint64_t bc = (idx < ifd.stripByteCounts.size()) ? ifd.stripByteCounts[idx] : (planeRowBytes * rows);
                    if (bc == 0 || off + bc > src.size()) continue;
                    std::vector<uint8_t> comp(static_cast<size_t>(bc));
                    if (!src.seek(off) || !src.readExact(comp.data(), comp.size())) return false;
                    std::vector<uint8_t> dec;
                    size_t expBytes = planeRowBytes * rows;
                    if (!DecompressChunk(ifd.compression, comp.data(), comp.size(), dec, expBytes)) return false;
                    if (ifd.predictor == 2 && (bps == 8 || bps == 16)) {
                        UndoHorizontalPredictor(dec.data(), W, rows, 1, bps, be);
                    }
                    for (uint32_t r = 0; r < rows; ++r) {
                        for (uint32_t x = 0; x < W; ++x) {
                            const uint8_t* sp = dec.data() + (static_cast<size_t>(r) * W + x) * bytesPerSample;
                            uint8_t* dp = rawImage.data() + ((static_cast<size_t>(y0 + r) * W + x) * spp + p) * bytesPerSample;
                            std::memcpy(dp, sp, bytesPerSample);
                        }
                    }
                }
            }
        }
    } else {
        // Tiled TIFF
        uint32_t tw = ifd.tileWidth, th = ifd.tileHeight;
        uint32_t tilesX = (W + tw - 1) / tw;
        uint32_t tilesY = (H + th - 1) / th;
        uint32_t tilesPerPlane = tilesX * tilesY;
        size_t tileSpp = isPlanar ? 1 : spp;
        size_t tileRowBytes = static_cast<size_t>(tw) * tileSpp * bytesPerSample;
        size_t tileBytes = tileRowBytes * th;

        uint32_t numPlanes = isPlanar ? spp : 1;
        for (uint32_t p = 0; p < numPlanes; ++p) {
            for (uint32_t ty = 0; ty < tilesY; ++ty) {
                for (uint32_t tx = 0; tx < tilesX; ++tx) {
                    size_t tidx = static_cast<size_t>(p) * tilesPerPlane + ty * tilesX + tx;
                    if (tidx >= ifd.tileOffsets.size()) continue;
                    uint64_t off = ifd.tileOffsets[tidx];
                    uint64_t bc = (tidx < ifd.tileByteCounts.size()) ? ifd.tileByteCounts[tidx] : tileBytes;
                    if (bc == 0 || off + bc > src.size()) continue;
                    std::vector<uint8_t> comp(static_cast<size_t>(bc));
                    if (!src.seek(off) || !src.readExact(comp.data(), comp.size())) return false;
                    std::vector<uint8_t> dec;
                    if (!DecompressChunk(ifd.compression, comp.data(), comp.size(), dec, tileBytes)) return false;
                    if (ifd.predictor == 2 && (bps == 8 || bps == 16)) {
                        UndoHorizontalPredictor(dec.data(), tw, th, static_cast<uint32_t>(tileSpp), bps, be);
                    }
                    uint32_t copyW = std::min<uint32_t>(tw, W - tx * tw);
                    uint32_t copyH = std::min<uint32_t>(th, H - ty * th);
                    for (uint32_t r = 0; r < copyH; ++r) {
                        uint32_t dy = ty * th + r;
                        if (!isPlanar) {
                            const uint8_t* sp = dec.data() + static_cast<size_t>(r) * tileRowBytes;
                            uint8_t* dp = rawImage.data() + (static_cast<size_t>(dy) * W + tx * tw) * spp * bytesPerSample;
                            std::memcpy(dp, sp, copyW * spp * bytesPerSample);
                        } else {
                            for (uint32_t c = 0; c < copyW; ++c) {
                                const uint8_t* sp = dec.data() + (static_cast<size_t>(r) * tw + c) * bytesPerSample;
                                uint8_t* dp = rawImage.data() + ((static_cast<size_t>(dy) * W + tx * tw + c) * spp + p) * bytesPerSample;
                                std::memcpy(dp, sp, bytesPerSample);
                            }
                        }
                    }
                }
            }
        }
    }

    // Convert rawImage -> BGRA
    DecodedImage full;
    full.width = W;
    full.height = H;
    full.meta = out.meta;
    full.bgra.assign(static_cast<size_t>(W) * H * 4, 255);

    auto readSampleFloat = [&](const uint8_t* p) -> float {
        if (bps == 8) return p[0] / 255.0f;
        if (bps == 16) {
            uint16_t v = be ? static_cast<uint16_t>((p[0] << 8) | p[1]) : static_cast<uint16_t>(p[0] | (p[1] << 8));
            return v / 65535.0f;
        }
        if (bps == 32) {
            uint32_t u = be
                ? ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3])
                : (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24));
            if (ifd.sampleFormat == 3) {
                float f = 0.0f;
                std::memcpy(&f, &u, sizeof(float));
                return f;
            }
            return static_cast<float>(u / 4294967295.0);
        }
        return 0.0f;
    };

    auto sampleU8 = [&](const uint8_t* px, uint32_t ch, bool isAlpha = false) -> uint8_t {
        const uint8_t* p = px + ch * bytesPerSample;
        if (bps == 8) return p[0];
        if (bps == 16) {
            uint16_t v = be ? static_cast<uint16_t>((p[0] << 8) | p[1]) : static_cast<uint16_t>(p[0] | (p[1] << 8));
            return static_cast<uint8_t>(v >> 8);
        }
        float f = readSampleFloat(p);
        return (ifd.sampleFormat == 3 && !isAlpha) ? FloatHdrToSrgbU8(f) : ClampFloatToU8(f);
    };

    bool hasAlpha = !ifd.extraSamples.empty() && (ifd.extraSamples[0] == 1 || ifd.extraSamples[0] == 2);
    bool assocAlpha = !ifd.extraSamples.empty() && ifd.extraSamples[0] == 1;
    if (!hasAlpha && ((ifd.photometric == 2 && spp >= 4) || (ifd.photometric <= 1 && spp >= 2) || (ifd.photometric == 5 && spp >= 5))) {
        hasAlpha = true;
    }
    full.meta.hasAlpha = hasAlpha;

    if (bps == 1) {
        for (uint32_t y = 0; y < H; ++y) {
            const uint8_t* srow = rawImage.data() + static_cast<size_t>(y) * rowBytesFull;
            uint8_t* drow = full.bgra.data() + static_cast<size_t>(y) * W * 4;
            for (uint32_t x = 0; x < W; ++x) {
                uint8_t bit = (srow[x >> 3] >> (7 - (x & 7))) & 1;
                uint8_t v = (ifd.photometric == 0) ? (bit ? 0 : 255) : (bit ? 255 : 0);
                drow[x * 4 + 0] = v;
                drow[x * 4 + 1] = v;
                drow[x * 4 + 2] = v;
                drow[x * 4 + 3] = 255;
            }
        }
    } else {
        const size_t pixelStride = spp * bytesPerSample;
        for (size_t i = 0; i < static_cast<size_t>(W) * H; ++i) {
            const uint8_t* px = rawImage.data() + i * pixelStride;
            uint8_t* dp = full.bgra.data() + i * 4;
            uint8_t r = 0, g = 0, b = 0, a = 255;

            if (ifd.photometric == 0 || ifd.photometric == 1) {
                uint8_t gv = sampleU8(px, 0);
                if (ifd.photometric == 0) gv = static_cast<uint8_t>(255 - gv);
                r = g = b = gv;
                if (hasAlpha && spp >= 2) a = sampleU8(px, 1, true);
            } else if (ifd.photometric == 2) {
                r = sampleU8(px, 0);
                g = (spp >= 2) ? sampleU8(px, 1) : r;
                b = (spp >= 3) ? sampleU8(px, 2) : r;
                if (hasAlpha && spp >= 4) a = sampleU8(px, 3, true);
            } else if (ifd.photometric == 3 && !ifd.colorMap.empty()) {
                size_t entries = ifd.colorMap.size() / 3;
                size_t idx = (bps == 8) ? px[0] : (be ? ((px[0] << 8) | px[1]) : (px[0] | (px[1] << 8)));
                if (idx < entries) {
                    r = static_cast<uint8_t>(ifd.colorMap[idx] >> 8);
                    g = static_cast<uint8_t>(ifd.colorMap[entries + idx] >> 8);
                    b = static_cast<uint8_t>(ifd.colorMap[entries * 2 + idx] >> 8);
                }
            } else if (ifd.photometric == 5 && spp >= 4) {
                float c = readSampleFloat(px + 0 * bytesPerSample);
                float m = readSampleFloat(px + 1 * bytesPerSample);
                float y = readSampleFloat(px + 2 * bytesPerSample);
                float k = readSampleFloat(px + 3 * bytesPerSample);
                CmykToRgb(c, m, y, k, r, g, b);
                if (hasAlpha && spp >= 5) a = sampleU8(px, 4, true);
            } else if (ifd.photometric == 8 && spp >= 3) {
                float L = readSampleFloat(px + 0 * bytesPerSample) * 100.0f;
                float aVal = static_cast<float>(static_cast<int8_t>(px[1]));
                float bVal = static_cast<float>(static_cast<int8_t>(px[2]));
                LabToRgb(L, aVal, bVal, r, g, b);
                if (hasAlpha && spp >= 4) a = sampleU8(px, 3, true);
            }

            // Un-premultiply if TIFF stores associated (premultiplied) alpha
            if (assocAlpha && a > 0 && a < 255) {
                r = ClampU8((static_cast<int>(r) * 255) / a);
                g = ClampU8((static_cast<int>(g) * 255) / a);
                b = ClampU8((static_cast<int>(b) * 255) / a);
            }

            dp[0] = b;
            dp[1] = g;
            dp[2] = r;
            dp[3] = a;
        }
    }

    if (opts.maxDimension > 0 && (full.width > opts.maxDimension || full.height > opts.maxDimension)) {
        return DownscaleImageBGRA(full, opts.maxDimension, out);
    }
    out = std::move(full);
    return true;
}

} // namespace bpeek
