#include "xmp_preview.h"

#include <algorithm>
#include <cstring>

namespace bpeek {
namespace {

inline int B64Val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

void ScanBufferForXmp(const std::string& text, XmpExtractionResult& out) {
    // Extract creator tool if present
    if (out.creatorTool.empty()) {
        const char* tags[] = {"<xmp:CreatorTool>", "<xap:CreatorTool>"};
        for (const char* t : tags) {
            size_t p = text.find(t);
            if (p != std::string::npos) {
                p += std::strlen(t);
                size_t e = text.find('<', p);
                if (e != std::string::npos && e > p && e - p < 120) {
                    std::string s = text.substr(p, e - p);
                    out.creatorTool.assign(s.begin(), s.end());
                    break;
                }
            }
        }
    }

    // Find all <xmpGImg:image>...</xmpGImg:image> or <xapGImg:image>...</xapGImg:image>
    const char* openTags[] = {"<xmpGImg:image>", "<xapGImg:image>"};
    const char* closeTags[] = {"</xmpGImg:image>", "</xapGImg:image>"};

    for (int ti = 0; ti < 2; ++ti) {
        size_t pos = 0;
        while (pos < text.size() && out.thumbnails.size() < 128) {
            size_t start = text.find(openTags[ti], pos);
            if (start == std::string::npos) break;
            size_t contentStart = start + std::strlen(openTags[ti]);
            size_t end = text.find(closeTags[ti], contentStart);
            if (end == std::string::npos) break;

            XmpThumbnail th;
            if (DecodeBase64Xmp(text.data() + contentStart, end - contentStart, th.jpegBytes) &&
                th.jpegBytes.size() > 64 &&
                th.jpegBytes[0] == 0xFF && th.jpegBytes[1] == 0xD8) {
                out.thumbnails.push_back(std::move(th));
            }
            pos = end + std::strlen(closeTags[ti]);
        }
    }
}

} // namespace

bool DecodeBase64Xmp(const char* data, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve((len * 3) / 4);

    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = data[i];
        // Skip XML numeric character entity &#xA; / &#xD; / &#10; used by Adobe XMP
        if (c == '&' && i + 4 < len && data[i + 1] == '#') {
            size_t semi = i + 2;
            while (semi < len && semi < i + 8 && data[semi] != ';') ++semi;
            if (semi < len && data[semi] == ';') {
                i = semi;
                continue;
            }
        }
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        if (c == '=') break;
        int v = B64Val(static_cast<unsigned char>(c));
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }
    return !out.empty();
}

bool ExtractXmpThumbnails(DataSource& src, XmpExtractionResult& out, size_t maxHeadBytes) {
    out.thumbnails.clear();
    uint64_t total = src.size();
    if (total == 0) return false;

    size_t headLen = static_cast<size_t>(std::min<uint64_t>(total, maxHeadBytes));
    std::string buf(headLen, '\0');
    if (!src.seek(0) || !src.readExact(&buf[0], headLen)) return false;
    ScanBufferForXmp(buf, out);

    // If file is larger than headLen and no thumbnails found yet, also scan tail (last 2 MB)
    if (out.thumbnails.empty() && total > headLen) {
        size_t tailLen = static_cast<size_t>(std::min<uint64_t>(total - headLen, 2 * 1024 * 1024));
        std::string tail(tailLen, '\0');
        if (src.seek(total - tailLen) && src.readExact(&tail[0], tailLen)) {
            ScanBufferForXmp(tail, out);
        }
    }

    return !out.thumbnails.empty();
}

} // namespace bpeek
