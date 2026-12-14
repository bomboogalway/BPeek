#pragma once

#include "stream_reader.h"
#include <cstdint>
#include <string>
#include <vector>

namespace bpeek {

struct XmpThumbnail {
    std::vector<uint8_t> jpegBytes;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct XmpExtractionResult {
    std::vector<XmpThumbnail> thumbnails; // Multi-page for INDD / AI
    std::wstring creatorTool;
};

// Scans a DataSource (up to maxScanBytes from head + tail) for XMP <xmpGImg:image> / <xapGImg:image> blocks
bool ExtractXmpThumbnails(DataSource& src, XmpExtractionResult& out, size_t maxHeadBytes = 4 * 1024 * 1024);

// Base64 decode helper (handles XMP &#xA; / whitespace)
bool DecodeBase64Xmp(const char* data, size_t len, std::vector<uint8_t>& out);

} // namespace bpeek
