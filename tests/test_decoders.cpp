#include "../src/common/image_decoder.h"
#include "../src/common/inflate.h"

#include <windows.h>
#include <gdiplus.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>

using namespace bpeek;

namespace {

int g_passed = 0;
int g_failed = 0;

void Check(bool cond, const char* name) {
    if (cond) {
        g_passed++;
        std::cout << "  [PASS] " << name << "\n";
    } else {
        g_failed++;
        std::cerr << "  [FAIL] " << name << "\n";
    }
}

void PushBE16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}

void PushBE32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}

void PushBE64(std::vector<uint8_t>& v, uint64_t x) {
    PushBE32(v, static_cast<uint32_t>(x >> 32));
    PushBE32(v, static_cast<uint32_t>(x & 0xFFFFFFFFULL));
}

void PushLE16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>(x >> 8));
}

void PushLE32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>(x >> 24));
}

void PushLE64(std::vector<uint8_t>& v, uint64_t x) {
    PushLE32(v, static_cast<uint32_t>(x & 0xFFFFFFFFULL));
    PushLE32(v, static_cast<uint32_t>(x >> 32));
}

// Wrap data in a valid zlib stored-block stream (RFC 1950 + RFC 1951 BTYPE=0)
std::vector<uint8_t> MakeZlibStored(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> out;
    out.push_back(0x78);
    out.push_back(0x01); // valid zlib header (0x7801 % 31 == 0)
    size_t pos = 0;
    while (pos < raw.size() || pos == 0) {
        size_t chunk = std::min<size_t>(65535, raw.size() - pos);
        bool last = (pos + chunk >= raw.size());
        out.push_back(last ? 0x01 : 0x00); // BFINAL | BTYPE=00
        uint16_t len = static_cast<uint16_t>(chunk);
        uint16_t nlen = static_cast<uint16_t>(~len);
        PushLE16(out, len);
        PushLE16(out, nlen);
        out.insert(out.end(), raw.begin() + pos, raw.begin() + pos + chunk);
        pos += chunk;
        if (last) break;
    }
    // Adler-32 trailer
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521;
        s2 = (s2 + s1) % 65521;
    }
    PushBE32(out, (s2 << 16) | s1);
    return out;
}

// Build a synthetic PSD or PSB file
std::vector<uint8_t> BuildSyntheticPsd(
    bool isPsb, uint32_t w, uint32_t h, uint16_t channels, uint16_t depth, uint16_t colorMode,
    uint16_t compression, const std::vector<uint8_t>& rawPlanes, bool withAlphaLayerFlag = false) {

    std::vector<uint8_t> f;
    f.insert(f.end(), {'8', 'B', 'P', 'S'});
    PushBE16(f, isPsb ? 2 : 1);
    for (int i = 0; i < 6; ++i) f.push_back(0);
    PushBE16(f, channels);
    PushBE32(f, h);
    PushBE32(f, w);
    PushBE16(f, depth);
    PushBE16(f, colorMode);

    // Color mode data = 0
    PushBE32(f, 0);

    // Image resources: add ResolutionInfo (1005) = 300 DPI
    std::vector<uint8_t> res;
    res.insert(res.end(), {'8', 'B', 'I', 'M'});
    PushBE16(res, 1005);
    res.push_back(0); res.push_back(0); // empty pascal name (padded to 2)
    PushBE32(res, 16);
    PushBE32(res, 300u << 16); PushBE16(res, 1); PushBE16(res, 1);
    PushBE32(res, 300u << 16); PushBE16(res, 1); PushBE16(res, 1);
    PushBE32(f, static_cast<uint32_t>(res.size()));
    f.insert(f.end(), res.begin(), res.end());

    // Layer & Mask section
    if (withAlphaLayerFlag) {
        // Minimal layer info with negative layerCount (-1) to flag merged alpha
        std::vector<uint8_t> lm;
        if (isPsb) PushBE64(lm, 2); else PushBE32(lm, 2);
        PushBE16(lm, static_cast<uint16_t>(static_cast<int16_t>(-1)));
        if (isPsb) PushBE64(f, lm.size()); else PushBE32(f, static_cast<uint32_t>(lm.size()));
        f.insert(f.end(), lm.begin(), lm.end());
    } else {
        if (isPsb) PushBE64(f, 0); else PushBE32(f, 0);
    }

    // Image data
    PushBE16(f, compression);
    if (compression == 0) {
        f.insert(f.end(), rawPlanes.begin(), rawPlanes.end());
    } else if (compression == 1) {
        // PackBits: encode each row as literal run
        size_t rowBytes = static_cast<size_t>(w) * (depth / 8);
        size_t totalRows = static_cast<size_t>(channels) * h;
        std::vector<std::vector<uint8_t>> rows(totalRows);
        for (size_t r = 0; r < totalRows; ++r) {
            rows[r].push_back(static_cast<uint8_t>(rowBytes - 1));
            rows[r].insert(rows[r].end(), rawPlanes.begin() + r * rowBytes, rawPlanes.begin() + (r + 1) * rowBytes);
        }
        for (size_t r = 0; r < totalRows; ++r) {
            if (isPsb) PushBE32(f, static_cast<uint32_t>(rows[r].size()));
            else PushBE16(f, static_cast<uint16_t>(rows[r].size()));
        }
        for (const auto& row : rows) f.insert(f.end(), row.begin(), row.end());
    } else if (compression == 2 || compression == 3) {
        std::vector<uint8_t> toZip = rawPlanes;
        if (compression == 3 && depth == 8) {
            size_t planeBytes = static_cast<size_t>(w) * h;
            for (uint16_t c = 0; c < channels; ++c) {
                for (uint32_t y = 0; y < h; ++y) {
                    uint8_t* row = toZip.data() + c * planeBytes + y * w;
                    for (int x = static_cast<int>(w) - 1; x >= 1; --x) {
                        row[x] = static_cast<uint8_t>(row[x] - row[x - 1]);
                    }
                }
            }
        }
        auto z = MakeZlibStored(toZip);
        f.insert(f.end(), z.begin(), z.end());
    }
    return f;
}

// Build a synthetic classic TIFF (single or multi-page)
std::vector<uint8_t> BuildSyntheticTiff(
    uint32_t w, uint32_t h, uint16_t compression, uint16_t predictor,
    const std::vector<std::vector<uint8_t>>& pageRgbData) {

    std::vector<uint8_t> f;
    f.insert(f.end(), {'I', 'I'});
    PushLE16(f, 42);
    PushLE32(f, 8); // First IFD at offset 8

    for (size_t p = 0; p < pageRgbData.size(); ++p) {
        std::vector<uint8_t> payload = pageRgbData[p];
        if (predictor == 2) {
            for (uint32_t y = 0; y < h; ++y) {
                uint8_t* row = payload.data() + y * w * 3;
                for (int x = static_cast<int>(w * 3) - 1; x >= 3; --x) {
                    row[x] = static_cast<uint8_t>(row[x] - row[x - 3]);
                }
            }
        }
        std::vector<uint8_t> encoded = (compression == 8) ? MakeZlibStored(payload) : payload;

        const uint16_t numEntries = 10;
        uint32_t ifdStart = static_cast<uint32_t>(f.size());
        uint32_t bpsOffset = ifdStart + 2 + numEntries * 12 + 4;
        uint32_t dataOffset = bpsOffset + 6;
        uint32_t nextIfd = (p + 1 < pageRgbData.size()) ? (dataOffset + static_cast<uint32_t>(encoded.size())) : 0;

        auto addEntry = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
            PushLE16(f, tag);
            PushLE16(f, type);
            PushLE32(f, count);
            PushLE32(f, val);
        };

        PushLE16(f, numEntries);
        addEntry(256, 4, 1, w);                                     // ImageWidth
        addEntry(257, 4, 1, h);                                     // ImageLength
        addEntry(258, 3, 3, bpsOffset);                             // BitsPerSample (8,8,8)
        addEntry(259, 3, 1, compression);                           // Compression
        addEntry(262, 3, 1, 2);                                     // Photometric = RGB
        addEntry(273, 4, 1, dataOffset);                            // StripOffsets
        addEntry(277, 3, 1, 3);                                     // SamplesPerPixel
        addEntry(278, 4, 1, h);                                     // RowsPerStrip
        addEntry(279, 4, 1, static_cast<uint32_t>(encoded.size())); // StripByteCounts
        addEntry(317, 3, 1, predictor);                             // Predictor
        PushLE32(f, nextIfd);

        PushLE16(f, 8); PushLE16(f, 8); PushLE16(f, 8);
        f.insert(f.end(), encoded.begin(), encoded.end());
    }
    return f;
}

// Build a synthetic BigTIFF (magic 43, 64-bit offsets)
std::vector<uint8_t> BuildSyntheticBigTiff(uint32_t w, uint32_t h, const std::vector<uint8_t>& rgbData) {
    std::vector<uint8_t> f;
    f.insert(f.end(), {'I', 'I'});
    PushLE16(f, 43);
    PushLE16(f, 8); // offset byte size
    PushLE16(f, 0); // constant 0
    PushLE64(f, 16); // First IFD at offset 16

    const uint64_t numEntries = 9;
    uint64_t dataOffset = 16 + 8 + numEntries * 20 + 8;

    auto addEntry = [&](uint16_t tag, uint16_t type, uint64_t count, uint64_t val) {
        PushLE16(f, tag);
        PushLE16(f, type);
        PushLE64(f, count);
        PushLE64(f, val);
    };

    PushLE64(f, numEntries);
    addEntry(256, 4, 1, w);
    addEntry(257, 4, 1, h);
    // 3x uint16 fits inline in 8 bytes for BigTIFF!
    uint64_t bpsInline = 8ULL | (8ULL << 16) | (8ULL << 32);
    addEntry(258, 3, 3, bpsInline);
    addEntry(259, 3, 1, 1); // Uncompressed
    addEntry(262, 3, 1, 2); // RGB
    addEntry(273, 16, 1, dataOffset);
    addEntry(277, 3, 1, 3);
    addEntry(278, 4, 1, h);
    addEntry(279, 16, 1, rgbData.size());
    PushLE64(f, 0); // next IFD = 0

    f.insert(f.end(), rgbData.begin(), rgbData.end());
    return f;
}

} // namespace

int main() {
    std::cout << "=== BPeek v2.0 Decoder Test Suite ===\n";

    // 1. PSD RGB 8-bit Raw + Alpha + 300 DPI
    {
        std::vector<uint8_t> planes = {
            // R (2x2)
            255, 0, 10, 200,
            // G (2x2)
            128, 255, 20, 100,
            // B (2x2)
            64, 32, 255, 50,
            // A (2x2)
            255, 128, 64, 0
        };
        auto psd = BuildSyntheticPsd(false, 2, 2, 4, 8, 3, 0, planes, true);
        MemoryDataSource ds(psd.data(), psd.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.width == 2 && img.height == 2, "PSD RGB8+Alpha Raw decode");
        Check(img.meta.format == ImageFormat::PSD && img.meta.hasAlpha && std::abs(img.meta.dpiX - 300.0) < 0.1, "PSD metadata (format, alpha, 300 DPI)");
        Check(img.bgra[0] == 64 && img.bgra[1] == 128 && img.bgra[2] == 255 && img.bgra[3] == 255, "PSD pixel(0,0) exact BGRA");
        Check(img.bgra[7] == 128 && img.bgra[15] == 0, "PSD alpha channel exact values");
    }

    // 2. PSB (Large Document v2) RLE PackBits
    {
        std::vector<uint8_t> planes = {
            10, 20, 30, 40,
            50, 60, 70, 80,
            90, 100, 110, 120
        };
        auto psb = BuildSyntheticPsd(true, 2, 2, 3, 8, 3, 1, planes, false);
        MemoryDataSource ds(psb.data(), psb.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.format == ImageFormat::PSB, "PSB v2 RLE PackBits decode");
        Check(img.bgra[0] == 90 && img.bgra[1] == 50 && img.bgra[2] == 10, "PSB pixel(0,0) exact BGR");
    }

    // 3. PSD ZIP + Horizontal Prediction (compression = 3)
    {
        std::vector<uint8_t> planes = {
            10, 30, 60, 100,
            20, 40, 80, 160,
            5, 15, 25, 35
        };
        auto psd = BuildSyntheticPsd(false, 2, 2, 3, 8, 3, 3, planes, false);
        MemoryDataSource ds(psd.data(), psd.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.compression == L"ZIP+Predict", "PSD ZIP+Prediction decode");
        Check(img.bgra[4] == 15 && img.bgra[5] == 40 && img.bgra[6] == 30, "PSD ZIP+Predict pixel(1,0) exact BGR");
    }

    // 4. PSD CMYK 8-bit (Photoshop inverted CMYK: 255 = 0% ink -> white)
    {
        std::vector<uint8_t> planes = {
            255, 0, // C: 0%, 100%
            255, 255, // M: 0%, 0%
            255, 255, // Y: 0%, 0%
            255, 255  // K: 0%, 0%
        };
        auto psd = BuildSyntheticPsd(false, 2, 1, 4, 8, 4, 0, planes, false);
        MemoryDataSource ds(psd.data(), psd.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.colorMode == L"CMYK", "PSD CMYK decode");
        Check(img.bgra[0] == 255 && img.bgra[1] == 255 && img.bgra[2] == 255, "PSD CMYK 0% ink -> white");
        Check(img.bgra[6] == 0 && img.bgra[5] > 200 && img.bgra[4] > 200, "PSD CMYK 100% Cyan -> cyan");
    }

    // 5. Multi-page TIFF with Deflate + Horizontal Predictor
    {
        std::vector<uint8_t> page0 = {255, 0, 0,  0, 255, 0,  0, 0, 255,  255, 255, 0};
        std::vector<uint8_t> page1 = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120};
        auto tiff = BuildSyntheticTiff(2, 2, 8, 2, {page0, page1});
        MemoryDataSource ds(tiff.data(), tiff.size());

        DecodedImage img0, img1;
        DecodeOptions opt0; opt0.pageIndex = 0;
        DecodeOptions opt1; opt1.pageIndex = 1;
        bool ok0 = DecodeImage(ds, img0, opt0);
        bool ok1 = DecodeImage(ds, img1, opt1);
        Check(ok0 && ok1 && img0.meta.pageCount == 2 && img1.meta.currentPage == 1, "Multi-page TIFF Deflate+Predictor decode");
        Check(img0.bgra[2] == 255 && img0.bgra[1] == 0 && img0.bgra[0] == 0, "TIFF Page 0 pixel(0,0) red");
        Check(img1.bgra[2] == 10 && img1.bgra[1] == 20 && img1.bgra[0] == 30, "TIFF Page 1 pixel(0,0) exact RGB");
    }

    // 6. BigTIFF (64-bit offsets)
    {
        std::vector<uint8_t> rgb = {12, 34, 56, 78, 90, 123};
        auto big = BuildSyntheticBigTiff(2, 1, rgb);
        MemoryDataSource ds(big.data(), big.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.format == ImageFormat::BigTIFF, "BigTIFF (64-bit IFD) decode");
        Check(img.bgra[2] == 12 && img.bgra[1] == 34 && img.bgra[0] == 56, "BigTIFF pixel(0,0) exact RGB");
    }

    // 7. SVG native GDI+ vector decode (rect + circle + transparency)
    {
        const std::string svg =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 64 64\">"
            "<rect x=\"0\" y=\"0\" width=\"32\" height=\"64\" fill=\"#DA541A\"/>"
            "<circle cx=\"48\" cy=\"32\" r=\"12\" fill=\"#5CC482\"/>"
            "</svg>";
        MemoryDataSource ds(reinterpret_cast<const uint8_t*>(svg.data()), svg.size());
        DecodeOptions opt;
        opt.maxDimension = 64;
        DecodedImage img;
        bool ok = DecodeImage(ds, img, opt);
        Check(ok && img.meta.format == ImageFormat::SVG && img.width == 64 && img.height == 64, "SVG GDI+ vector decode");
        // Pixel at (10, 32) should be Safety Orange #DA541A (R=218, G=84, B=26, A=255)
        const uint8_t* pOrange = &img.bgra[(32 * 64 + 10) * 4];
        Check(pOrange[2] == 218 && pOrange[1] == 84 && pOrange[0] == 26 && pOrange[3] == 255, "SVG rect exact Safety Orange pixel");
        // Pixel at (60, 4) should be transparent (A=0)
        const uint8_t* pTrans = &img.bgra[(4 * 64 + 60) * 4];
        Check(pTrans[3] == 0, "SVG transparent background alpha == 0");
    }

    // 8. DOS Binary EPS with embedded TIFF preview
    {
        std::vector<uint8_t> rgb = {200, 100, 50,  10, 20, 30,  40, 50, 60,  70, 80, 90};
        auto tiff = BuildSyntheticTiff(2, 2, 1, 1, {rgb});
        std::vector<uint8_t> eps;
        eps.insert(eps.end(), {0xC5, 0xD0, 0xD3, 0xC6});
        PushLE32(eps, 30); PushLE32(eps, 0); // PS off/len
        PushLE32(eps, 0);  PushLE32(eps, 0); // WMF off/len
        PushLE32(eps, 30); PushLE32(eps, static_cast<uint32_t>(tiff.size())); // TIFF off/len
        PushLE16(eps, 0xFFFF); // checksum
        eps.insert(eps.end(), tiff.begin(), tiff.end());

        MemoryDataSource ds(eps.data(), eps.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.format == ImageFormat::EPS && img.width == 2 && img.height == 2, "DOS Binary EPS (embedded TIFF) decode");
        Check(img.bgra[2] == 200 && img.bgra[1] == 100 && img.bgra[0] == 50, "DOS EPS pixel(0,0) exact RGB");
    }

    // 9. ASCII EPSI (%%BeginPreview 1-bit hex bitmap)
    {
        const std::string epsi =
            "%!PS-Adobe-3.0 EPSF-3.0\n"
            "%%BoundingBox: 0 0 8 2\n"
            "%%BeginPreview: 8 2 1 2\n"
            "% F0\n"
            "% 0F\n"
            "%%EndPreview\n";
        MemoryDataSource ds(reinterpret_cast<const uint8_t*>(epsi.data()), epsi.size());
        DecodedImage img;
        bool ok = DecodeImage(ds, img);
        Check(ok && img.meta.format == ImageFormat::EPS && img.width == 8 && img.height == 2, "ASCII EPSI %%BeginPreview decode");
        Check(img.bgra[0] == 0 && img.bgra[4 * 4] == 255, "EPSI row 0 black/white pixels");
    }

    // 10. Adobe Illustrator (.ai) & InDesign (.indd) magic sniffing + XMP multi-page JPEG decode
    {
        // Generate a real 100% valid 4x4 JPEG in memory via GDI+ and base64-encode it
        auto makeValidBase64Jpeg = []() -> std::string {
            Gdiplus::GdiplusStartupInput gsi;
            ULONG_PTR tok = 0;
            Gdiplus::GdiplusStartup(&tok, &gsi, nullptr);
            std::vector<uint8_t> jpegBytes;
            {
                Gdiplus::Bitmap bmp(4, 4, PixelFormat24bppRGB);
                Gdiplus::Graphics g(&bmp);
                g.Clear(Gdiplus::Color(255, 218, 84, 26));
                CLSID jpegClsid = {0x557cf401, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
                IStream* mem = nullptr;
                if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) && mem) {
                    if (bmp.Save(mem, &jpegClsid, nullptr) == Gdiplus::Ok) {
                        STATSTG st{};
                        if (SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
                            LARGE_INTEGER zero{};
                            mem->Seek(zero, STREAM_SEEK_SET, nullptr);
                            jpegBytes.resize(static_cast<size_t>(st.cbSize.QuadPart));
                            ULONG got = 0;
                            mem->Read(jpegBytes.data(), static_cast<ULONG>(jpegBytes.size()), &got);
                        }
                    }
                    mem->Release();
                }
            }
            Gdiplus::GdiplusShutdown(tok);

            static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            for (size_t i = 0; i < jpegBytes.size(); i += 3) {
                uint32_t v = static_cast<uint32_t>(jpegBytes[i]) << 16;
                if (i + 1 < jpegBytes.size()) v |= static_cast<uint32_t>(jpegBytes[i + 1]) << 8;
                if (i + 2 < jpegBytes.size()) v |= static_cast<uint32_t>(jpegBytes[i + 2]);
                out.push_back(kB64[(v >> 18) & 63]);
                out.push_back(kB64[(v >> 12) & 63]);
                out.push_back((i + 1 < jpegBytes.size()) ? kB64[(v >> 6) & 63] : '=');
                out.push_back((i + 2 < jpegBytes.size()) ? kB64[v & 63] : '=');
            }
            return out;
        };

        const std::string b64Jpeg = makeValidBase64Jpeg();
        const std::string aiData =
            "%PDF-1.6\n"
            "<x:xmpmeta><xmp:Thumbnails><rdf:Alt><rdf:li>"
            "<xmpGImg:image>" + b64Jpeg + "</xmpGImg:image>"
            "</rdf:li></rdf:Alt></xmp:Thumbnails></x:xmpmeta>\n";
        MemoryDataSource dsAi(reinterpret_cast<const uint8_t*>(aiData.data()), aiData.size());
        Check(DetectFormat(dsAi) == ImageFormat::AI, "AI (%PDF-) format detection");
        DecodedImage aiImg;
        bool okAi = DecodeImage(dsAi, aiImg);
        Check(okAi && aiImg.meta.format == ImageFormat::AI && aiImg.width == 4 && aiImg.height == 4, "AI XMP JPEG preview decode");

        // Multi-page InDesign (.indd) magic header + 2 XMP page thumbnails
        std::vector<uint8_t> indd = {
            0x06, 0x06, 0xED, 0xF5, 0xD8, 0x1D, 0x46, 0xE5,
            0xBD, 0x31, 0xEF, 0xE7, 0xFE, 0x74, 0xB7, 0x1D
        };
        const std::string inddXmp =
            "<xmpGImg:image>" + b64Jpeg + "</xmpGImg:image>"
            "<xmpGImg:image>" + b64Jpeg + "</xmpGImg:image>";
        indd.insert(indd.end(), inddXmp.begin(), inddXmp.end());
        MemoryDataSource dsIndd(indd.data(), indd.size());
        Check(DetectFormat(dsIndd) == ImageFormat::INDD, "InDesign (.indd) magic GUID detection");
        DecodeOptions optP2;
        optP2.pageIndex = 1;
        DecodedImage inddImg;
        bool okIndd = DecodeImage(dsIndd, inddImg, optP2);
        Check(okIndd && inddImg.meta.format == ImageFormat::INDD && inddImg.meta.pageCount == 2 && inddImg.meta.currentPage == 1,
              "InDesign (.indd) multi-page XMP preview decode");
    }

    std::cout << "\nResults: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
