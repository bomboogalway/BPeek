#include "creative_decoders.h"
#include "color_convert.h"
#include "tiff_decoder.h"
#include "xmp_preview.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bpeek {
namespace {

inline int HexNib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Parse standard ASCII EPSI %%BeginPreview: <w> <h> <depth> <lines>
bool TryDecodeEpsiPreview(const std::string& text, DecodedImage& out) {
    size_t pos = text.find("%%BeginPreview:");
    if (pos == std::string::npos) return false;
    pos += 15;

    uint32_t w = 0, h = 0, depth = 1, lines = 0;
    if (sscanf(text.c_str() + pos, "%u %u %u %u", &w, &h, &depth, &lines) < 3) return false;
    if (w == 0 || h == 0 || w > 8192 || h > 8192) return false;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8) return false;

    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) return false;
    size_t endPos = text.find("%%EndPreview", nl);
    if (endPos == std::string::npos) endPos = text.size();

    std::vector<uint8_t> bytes;
    size_t rowBits = static_cast<size_t>(w) * depth;
    size_t rowBytes = (rowBits + 7) / 8;
    bytes.reserve(rowBytes * h);

    int hi = -1;
    for (size_t i = nl + 1; i < endPos && bytes.size() < rowBytes * h; ++i) {
        char c = text[i];
        if (c == '%' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        int n = HexNib(c);
        if (n < 0) continue;
        if (hi < 0) hi = n;
        else {
            bytes.push_back(static_cast<uint8_t>((hi << 4) | n));
            hi = -1;
        }
    }
    if (bytes.size() < rowBytes * h) bytes.resize(rowBytes * h, 0);

    out.width = w;
    out.height = h;
    out.bgra.resize(static_cast<size_t>(w) * h * 4);

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* srow = bytes.data() + static_cast<size_t>(y) * rowBytes;
        uint8_t* drow = out.bgra.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t g = 255;
            if (depth == 1) {
                uint8_t bit = (srow[x >> 3] >> (7 - (x & 7))) & 1;
                g = bit ? 0 : 255; // EPSI 1=black, 0=white
            } else if (depth == 8) {
                g = static_cast<uint8_t>(255 - srow[x]);
            } else if (depth == 4) {
                uint8_t nib = (x & 1) ? (srow[x >> 1] & 0x0F) : (srow[x >> 1] >> 4);
                g = static_cast<uint8_t>(255 - nib * 17);
            } else if (depth == 2) {
                uint8_t v = (srow[x >> 2] >> (6 - 2 * (x & 3))) & 3;
                g = static_cast<uint8_t>(255 - v * 85);
            }
            drow[x * 4 + 0] = g;
            drow[x * 4 + 1] = g;
            drow[x * 4 + 2] = g;
            drow[x * 4 + 3] = 255;
        }
    }
    return true;
}

bool DecodeFromXmpPages(DataSource& src, ImageFormat fmt, DecodedImage& out, const DecodeOptions& opts) {
    XmpExtractionResult xmp;
    if (!ExtractXmpThumbnails(src, xmp) || xmp.thumbnails.empty()) return false;

    uint32_t pageIdx = std::min<uint32_t>(opts.pageIndex, static_cast<uint32_t>(xmp.thumbnails.size() - 1));
    const auto& th = xmp.thumbnails[pageIdx];

    DecodedImage decoded;
    if (!DecodeJpegBufferWIC(th.jpegBytes.data(), th.jpegBytes.size(), decoded) || !decoded.valid()) {
        return false;
    }

    decoded.meta.format = fmt;
    decoded.meta.originalWidth = decoded.width;
    decoded.meta.originalHeight = decoded.height;
    decoded.meta.bitsPerChannel = 8;
    decoded.meta.channels = 3;
    decoded.meta.colorMode = L"RGB";
    decoded.meta.compression = L"XMP JPEG";
    decoded.meta.pageCount = static_cast<uint32_t>(xmp.thumbnails.size());
    decoded.meta.currentPage = pageIdx;
    decoded.meta.fileSizeBytes = src.size();
    decoded.meta.usedEmbeddedThumb = true;

    if (opts.maxDimension > 0 && (decoded.width > opts.maxDimension || decoded.height > opts.maxDimension)) {
        return DownscaleImageBGRA(decoded, opts.maxDimension, out);
    }
    out = std::move(decoded);
    return true;
}

} // namespace

bool DecodeEPS(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    if (!src.seek(0)) return false;
    uint8_t hdr[4] = {};
    if (!src.readExact(hdr, 4)) return false;

    // 1. DOS EPS Binary Header (C5 D0 D3 C6) -> often embeds a full TIFF preview!
    if (hdr[0] == 0xC5 && hdr[1] == 0xD0 && hdr[2] == 0xD3 && hdr[3] == 0xC6) {
        uint32_t psOff = 0, psLen = 0, wmfOff = 0, wmfLen = 0, tiffOff = 0, tiffLen = 0;
        if (src.readLE32(psOff) && src.readLE32(psLen) &&
            src.readLE32(wmfOff) && src.readLE32(wmfLen) &&
            src.readLE32(tiffOff) && src.readLE32(tiffLen)) {
            if (tiffOff > 0 && tiffLen > 16 && static_cast<uint64_t>(tiffOff) + tiffLen <= src.size()) {
                std::vector<uint8_t> tiffBuf(tiffLen);
                if (src.seek(tiffOff) && src.readExact(tiffBuf.data(), tiffLen)) {
                    MemoryDataSource tiffSrc(tiffBuf.data(), tiffBuf.size());
                    DecodedImage img;
                    if (DecodeTIFF(tiffSrc, img, opts) && img.valid()) {
                        img.meta.format = ImageFormat::EPS;
                        img.meta.fileSizeBytes = src.size();
                        img.meta.compression = L"DOS EPS TIFF";
                        out = std::move(img);
                        return true;
                    }
                }
            }
        }
    }

    // 2. XMP embedded JPEG preview (Illustrator / Photoshop EPS)
    if (DecodeFromXmpPages(src, ImageFormat::EPS, out, opts)) {
        return true;
    }

    // 3. ASCII EPSI %%BeginPreview hex raster preview
    size_t scanLen = static_cast<size_t>(std::min<uint64_t>(src.size(), 2 * 1024 * 1024));
    std::string text(scanLen, '\0');
    if (src.seek(0) && src.readExact(&text[0], scanLen)) {
        DecodedImage epsi;
        if (TryDecodeEpsiPreview(text, epsi) && epsi.valid()) {
            epsi.meta.format = ImageFormat::EPS;
            epsi.meta.originalWidth = epsi.width;
            epsi.meta.originalHeight = epsi.height;
            epsi.meta.bitsPerChannel = 8;
            epsi.meta.channels = 1;
            epsi.meta.colorMode = L"Grayscale";
            epsi.meta.compression = L"EPSI Preview";
            epsi.meta.fileSizeBytes = src.size();
            if (opts.maxDimension > 0 && (epsi.width > opts.maxDimension || epsi.height > opts.maxDimension)) {
                return DownscaleImageBGRA(epsi, opts.maxDimension, out);
            }
            out = std::move(epsi);
            return true;
        }
    }

    return false;
}

bool DecodeAI(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    // 1. Modern Illustrator (.ai) files embed crisp XMP JPEG preview(s)
    if (DecodeFromXmpPages(src, ImageFormat::AI, out, opts)) {
        return true;
    }
    // 2. Legacy Illustrator (.ai) files are EPS-based
    if (DecodeEPS(src, out, opts)) {
        out.meta.format = ImageFormat::AI;
        return true;
    }
    return false;
}

bool DecodeINDD(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    // Adobe InDesign (.indd) embeds per-page XMP JPEG previews
    return DecodeFromXmpPages(src, ImageFormat::INDD, out, opts);
}

} // namespace bpeek
