#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bpeek {

enum class ImageFormat {
    Unknown = 0,
    PSD,
    PSB,
    TIFF,
    BigTIFF,
    AI,
    EPS,
    SVG,
    INDD
};

struct ImageMetadata {
    ImageFormat format = ImageFormat::Unknown;
    uint32_t originalWidth = 0;
    uint32_t originalHeight = 0;
    uint16_t bitsPerChannel = 8;
    uint16_t channels = 0;
    std::wstring colorMode;     // e.g. L"RGB", L"CMYK", L"Grayscale", L"Lab"
    std::wstring compression;   // e.g. L"RLE", L"ZIP", L"LZW", L"Raw"
    double dpiX = 0.0;
    double dpiY = 0.0;
    uint32_t layerCount = 0;    // PSD/PSB layer count
    uint32_t pageCount = 1;     // Multi-page TIFF count
    uint32_t currentPage = 0;   // 0-based page index
    uint64_t fileSizeBytes = 0;
    bool hasAlpha = false;
    bool usedEmbeddedThumb = false;
    bool usedLayerFallback = false;
};

struct DecodedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    // Straight (non-premultiplied) BGRA 8-bit per channel, top-down, stride = width * 4
    std::vector<uint8_t> bgra;
    ImageMetadata meta;

    bool valid() const {
        return width > 0 && height > 0 && bgra.size() == static_cast<size_t>(width) * height * 4;
    }
};

inline const wchar_t* FormatName(ImageFormat fmt) {
    switch (fmt) {
        case ImageFormat::PSD:     return L"PSD";
        case ImageFormat::PSB:     return L"PSB";
        case ImageFormat::TIFF:    return L"TIFF";
        case ImageFormat::BigTIFF: return L"BigTIFF";
        case ImageFormat::AI:      return L"AI";
        case ImageFormat::EPS:     return L"EPS";
        case ImageFormat::SVG:     return L"SVG";
        case ImageFormat::INDD:    return L"INDD";
        default:                   return L"Image";
    }
}

} // namespace bpeek
