#pragma once

#include "image_types.h"
#include "psd_decoder.h" // DecodeOptions
#include "stream_reader.h"

namespace bpeek {

// Adobe Illustrator (.ai): PDF-compatible XMP preview, embedded JPEG stream, or EPS preview
bool DecodeAI(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

// Encapsulated PostScript (.eps): DOS Binary TIFF preview, XMP preview, or EPSI %%BeginPreview
bool DecodeEPS(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

// Adobe InDesign (.indd): Multi-page XMP thumbnail/preview extraction
bool DecodeINDD(DataSource& src, DecodedImage& out, const DecodeOptions& opts = {});

} // namespace bpeek
