#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bpeek {

// Minimal, zero-dependency RFC 1951 (Deflate) + RFC 1950 (Zlib) decompressor.
// Used for ZIP-compressed PSD/PSB (compression 2 & 3) and Deflate TIFF (8 & 32946).
bool InflateRaw(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput = 512ULL * 1024 * 1024);
bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput = 512ULL * 1024 * 1024);

// Optional minimal stored/zlib helper (also useful for tests)
bool InflateAuto(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput = 512ULL * 1024 * 1024);

} // namespace bpeek
