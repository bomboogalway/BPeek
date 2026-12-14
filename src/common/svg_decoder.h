#pragma once

#include "image_types.h"
#include "psd_decoder.h" // DecodeOptions
#include "stream_reader.h"

namespace bpeek {

bool DecodeSVG(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

} // namespace bpeek
