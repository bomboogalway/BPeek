#pragma once

#include "image_types.h"
#include "psd_decoder.h"
#include "stream_reader.h"
#include <string>

namespace bpeek {

// Sniffs file magic bytes (8BPS, II/MM TIFF/BigTIFF) and dispatches to the right decoder.
ImageFormat DetectFormat(DataSource& src);

bool DecodeImage(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

bool DecodeImageFromFile(const std::wstring& path, DecodedImage& out, const DecodeOptions& opts = {});

#ifdef _WIN32
bool DecodeImageFromStream(IStream* stream, DecodedImage& out, const DecodeOptions& opts = {});
#endif

} // namespace bpeek
