#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <objidl.h>
#endif

namespace bpeek {

class DataSource {
public:
    virtual ~DataSource() = default;
    virtual uint64_t size() const = 0;
    virtual uint64_t tell() const = 0;
    virtual bool seek(uint64_t pos) = 0;
    virtual size_t read(void* dst, size_t bytes) = 0;

    bool readExact(void* dst, size_t bytes) {
        return read(dst, bytes) == bytes;
    }

    bool skip(uint64_t bytes) {
        return seek(tell() + bytes);
    }

    bool readU8(uint8_t& v) { return readExact(&v, 1); }

    bool readBE16(uint16_t& v) {
        uint8_t b[2];
        if (!readExact(b, 2)) return false;
        v = static_cast<uint16_t>((b[0] << 8) | b[1]);
        return true;
    }

    bool readBE32(uint32_t& v) {
        uint8_t b[4];
        if (!readExact(b, 4)) return false;
        v = (static_cast<uint32_t>(b[0]) << 24) |
            (static_cast<uint32_t>(b[1]) << 16) |
            (static_cast<uint32_t>(b[2]) << 8)  |
            static_cast<uint32_t>(b[3]);
        return true;
    }

    bool readBE64(uint64_t& v) {
        uint32_t hi = 0, lo = 0;
        if (!readBE32(hi) || !readBE32(lo)) return false;
        v = (static_cast<uint64_t>(hi) << 32) | lo;
        return true;
    }

    bool readLE16(uint16_t& v) {
        uint8_t b[2];
        if (!readExact(b, 2)) return false;
        v = static_cast<uint16_t>(b[0] | (b[1] << 8));
        return true;
    }

    bool readLE32(uint32_t& v) {
        uint8_t b[4];
        if (!readExact(b, 4)) return false;
        v = static_cast<uint32_t>(b[0]) |
            (static_cast<uint32_t>(b[1]) << 8) |
            (static_cast<uint32_t>(b[2]) << 16) |
            (static_cast<uint32_t>(b[3]) << 24);
        return true;
    }

    bool readLE64(uint64_t& v) {
        uint32_t lo = 0, hi = 0;
        if (!readLE32(lo) || !readLE32(hi)) return false;
        v = (static_cast<uint64_t>(hi) << 32) | lo;
        return true;
    }

    bool readU16(bool bigEndian, uint16_t& v) { return bigEndian ? readBE16(v) : readLE16(v); }
    bool readU32(bool bigEndian, uint32_t& v) { return bigEndian ? readBE32(v) : readLE32(v); }
    bool readU64(bool bigEndian, uint64_t& v) { return bigEndian ? readBE64(v) : readLE64(v); }
};

class MemoryDataSource final : public DataSource {
public:
    MemoryDataSource(const uint8_t* data, size_t size) : data_(data), size_(size), pos_(0) {}

    uint64_t size() const override { return size_; }
    uint64_t tell() const override { return pos_; }

    bool seek(uint64_t pos) override {
        if (pos > size_) return false;
        pos_ = static_cast<size_t>(pos);
        return true;
    }

    size_t read(void* dst, size_t bytes) override {
        if (pos_ >= size_) return 0;
        size_t avail = size_ - pos_;
        size_t n = bytes < avail ? bytes : avail;
        if (n > 0) {
            std::memcpy(dst, data_ + pos_, n);
            pos_ += n;
        }
        return n;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

#ifdef _WIN32
class Win32StreamDataSource final : public DataSource {
public:
    explicit Win32StreamDataSource(IStream* stream) : stream_(stream), size_(0), pos_(0) {
        if (stream_) {
            STATSTG st{};
            if (SUCCEEDED(stream_->Stat(&st, STATFLAG_NONAME))) {
                size_ = st.cbSize.QuadPart;
            } else {
                LARGE_INTEGER zero{};
                ULARGE_INTEGER endPos{};
                if (SUCCEEDED(stream_->Seek(zero, STREAM_SEEK_END, &endPos))) {
                    size_ = endPos.QuadPart;
                    stream_->Seek(zero, STREAM_SEEK_SET, nullptr);
                }
            }
        }
    }

    uint64_t size() const override { return size_; }
    uint64_t tell() const override { return pos_; }

    bool seek(uint64_t pos) override {
        if (!stream_ || pos > size_) return false;
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(pos);
        ULARGE_INTEGER newPos{};
        if (FAILED(stream_->Seek(li, STREAM_SEEK_SET, &newPos))) return false;
        pos_ = newPos.QuadPart;
        return true;
    }

    size_t read(void* dst, size_t bytes) override {
        if (!stream_ || bytes == 0) return 0;
        size_t total = 0;
        uint8_t* out = static_cast<uint8_t*>(dst);
        while (total < bytes) {
            ULONG chunk = static_cast<ULONG>((bytes - total) > 0x40000000ULL ? 0x40000000ULL : (bytes - total));
            ULONG got = 0;
            HRESULT hr = stream_->Read(out + total, chunk, &got);
            total += got;
            pos_ += got;
            if (FAILED(hr) || got == 0) break;
        }
        return total;
    }

private:
    IStream* stream_;
    uint64_t size_;
    uint64_t pos_;
};
#endif

} // namespace bpeek
