#include "image_decoder.h"
#include "creative_decoders.h"
#include "psd_decoder.h"
#include "svg_decoder.h"
#include "tiff_decoder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace bpeek {

namespace {

#ifdef _WIN32
class Win32FileDataSource final : public DataSource {
public:
    explicit Win32FileDataSource(HANDLE hFile) : file_(hFile), size_(0), pos_(0) {
        if (file_ != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            if (GetFileSizeEx(file_, &sz)) size_ = static_cast<uint64_t>(sz.QuadPart);
        }
    }
    ~Win32FileDataSource() override {
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    }

    bool valid() const { return file_ != INVALID_HANDLE_VALUE; }
    uint64_t size() const override { return size_; }
    uint64_t tell() const override { return pos_; }

    bool seek(uint64_t pos) override {
        if (file_ == INVALID_HANDLE_VALUE || pos > size_) return false;
        LARGE_INTEGER li{}, newPos{};
        li.QuadPart = static_cast<LONGLONG>(pos);
        if (!SetFilePointerEx(file_, li, &newPos, FILE_BEGIN)) return false;
        pos_ = static_cast<uint64_t>(newPos.QuadPart);
        return true;
    }

    size_t read(void* dst, size_t bytes) override {
        if (file_ == INVALID_HANDLE_VALUE || bytes == 0) return 0;
        size_t total = 0;
        uint8_t* out = static_cast<uint8_t*>(dst);
        while (total < bytes) {
            DWORD chunk = static_cast<DWORD>((bytes - total) > 0x40000000ULL ? 0x40000000ULL : (bytes - total));
            DWORD got = 0;
            if (!ReadFile(file_, out + total, chunk, &got, nullptr) || got == 0) break;
            total += got;
            pos_ += got;
        }
        return total;
    }

private:
    HANDLE file_;
    uint64_t size_;
    uint64_t pos_;
};
#endif

} // namespace

ImageFormat DetectFormat(DataSource& src) {
    if (!src.seek(0)) return ImageFormat::Unknown;
    uint8_t hdr[512] = {};
    size_t got = src.read(hdr, sizeof(hdr));
    src.seek(0);
    if (got < 4) return ImageFormat::Unknown;

    // 1. PSD / PSB
    if (got >= 6 && std::memcmp(hdr, "8BPS", 4) == 0) {
        uint16_t ver = static_cast<uint16_t>((hdr[4] << 8) | hdr[5]);
        if (ver == 1) return ImageFormat::PSD;
        if (ver == 2) return ImageFormat::PSB;
    }

    // 2. TIFF / BigTIFF
    if (hdr[0] == 'I' && hdr[1] == 'I') {
        uint16_t magic = static_cast<uint16_t>(hdr[2] | (hdr[3] << 8));
        if (magic == 42) return ImageFormat::TIFF;
        if (magic == 43) return ImageFormat::BigTIFF;
    }
    if (hdr[0] == 'M' && hdr[1] == 'M') {
        uint16_t magic = static_cast<uint16_t>((hdr[2] << 8) | hdr[3]);
        if (magic == 42) return ImageFormat::TIFF;
        if (magic == 43) return ImageFormat::BigTIFF;
    }

    // 3. Adobe InDesign (.indd): 16-byte GUID 06 06 ED F5 D8 1D 46 E5 BD 31 EF E7 FE 74 B7 1D
    static const uint8_t kInddMagic[16] = {
        0x06, 0x06, 0xED, 0xF5, 0xD8, 0x1D, 0x46, 0xE5,
        0xBD, 0x31, 0xEF, 0xE7, 0xFE, 0x74, 0xB7, 0x1D
    };
    if (got >= 16 && std::memcmp(hdr, kInddMagic, 16) == 0) {
        return ImageFormat::INDD;
    }

    // 4. DOS Binary EPS (C5 D0 D3 C6)
    if (hdr[0] == 0xC5 && hdr[1] == 0xD0 && hdr[2] == 0xD3 && hdr[3] == 0xC6) {
        return ImageFormat::EPS;
    }

    // 5. Modern Adobe Illustrator (.ai) saved as PDF-compatible (%PDF-)
    if (got >= 5 && std::memcmp(hdr, "%PDF-", 5) == 0) {
        return ImageFormat::AI;
    }

    // 6. ASCII PostScript / EPS / Legacy AI (%!PS-Adobe)
    if (got >= 4 && std::memcmp(hdr, "%!PS", 4) == 0) {
        std::string headStr(reinterpret_cast<const char*>(hdr), got);
        if (headStr.find("Illustrator") != std::string::npos) return ImageFormat::AI;
        return ImageFormat::EPS;
    }

    // 7. SVG (XML or <svg tag, with optional UTF-8 BOM)
    {
        size_t off = (got >= 3 && hdr[0] == 0xEF && hdr[1] == 0xBB && hdr[2] == 0xBF) ? 3 : 0;
        std::string headStr(reinterpret_cast<const char*>(hdr + off), got - off);
        if (headStr.find("<svg") != std::string::npos || headStr.find("<SVG") != std::string::npos) {
            return ImageFormat::SVG;
        }
    }

    return ImageFormat::Unknown;
}

bool DecodeImage(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    ImageFormat fmt = DetectFormat(src);
    switch (fmt) {
        case ImageFormat::PSD:
        case ImageFormat::PSB:
            return DecodePSD(src, out, opts);
        case ImageFormat::TIFF:
        case ImageFormat::BigTIFF:
            return DecodeTIFF(src, out, opts);
        case ImageFormat::AI:
            return DecodeAI(src, out, opts);
        case ImageFormat::EPS:
            return DecodeEPS(src, out, opts);
        case ImageFormat::SVG:
            return DecodeSVG(src, out, opts);
        case ImageFormat::INDD:
            return DecodeINDD(src, out, opts);
        default:
            return false;
    }
}

bool DecodeImageFromFile(const std::wstring& path, DecodedImage& out, const DecodeOptions& opts) {
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    Win32FileDataSource src(h);
    return DecodeImage(src, out, opts);
#else
    return false;
#endif
}

#ifdef _WIN32
bool DecodeImageFromStream(IStream* stream, DecodedImage& out, const DecodeOptions& opts) {
    if (!stream) return false;
    Win32StreamDataSource src(stream);
    return DecodeImage(src, out, opts);
}
#endif

} // namespace bpeek
