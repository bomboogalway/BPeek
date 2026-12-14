#pragma once

#include "image_types.h"
#include "psd_decoder.h" // for DecodeOptions
#include "stream_reader.h"

namespace bpeek {

bool DecodeTIFF(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

} // namespace bpeek
