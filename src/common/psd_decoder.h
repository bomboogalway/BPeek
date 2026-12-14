#pragma once

#include "image_types.h"
#include "stream_reader.h"

namespace bpeek {

struct DecodeOptions {
    uint32_t maxDimension = 4096;     // Downscale if larger than this (0 = no cap)
    bool preferEmbeddedThumb = false; // For Explorer thumbnails, use IRB 1036/1033 if >= maxDimension
    uint32_t pageIndex = 0;           // For multi-page TIFFs
};

bool DecodePSD(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

// Helper to decode an embedded JPEG buffer via WIC (Windows) when available
bool DecodeJpegBufferWIC(const uint8_t* data, size_t len, DecodedImage& out);

} // namespace bpeek
