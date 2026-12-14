#include "inflate.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace bpeek {
namespace {

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool fill(int n) {
        while (bitCount < n) {
            if (pos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[pos++]) << bitCount;
            bitCount += 8;
        }
        return true;
    }

    bool readBits(int n, uint32_t& out) {
        if (n == 0) { out = 0; return true; }
        if (!fill(n)) return false;
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCount -= n;
        return true;
    }

    void alignByte() {
        int drop = bitCount & 7;
        bitBuf >>= drop;
        bitCount -= drop;
    }

    bool readByteAligned(uint8_t& out) {
        if (bitCount >= 8) {
            out = static_cast<uint8_t>(bitBuf & 0xFF);
            bitBuf >>= 8;
            bitCount -= 8;
            return true;
        }
        if (pos >= size) return false;
        out = data[pos++];
        return true;
    }
};

struct HuffmanTree {
    static constexpr int MAX_BITS = 15;
    std::array<int, MAX_BITS + 1> count{};
    std::array<int, MAX_BITS + 1> firstCode{};
    std::array<int, MAX_BITS + 1> firstSymbol{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t* lengths, int numSymbols) {
        count.fill(0);
        for (int i = 0; i < numSymbols; ++i) {
            if (lengths[i] > MAX_BITS) return false;
            if (lengths[i] > 0) count[lengths[i]]++;
        }

        int code = 0;
        int idx = 0;
        for (int bits = 1; bits <= MAX_BITS; ++bits) {
            code = (code + count[bits - 1]) << 1;
            firstCode[bits] = code;
            firstSymbol[bits] = idx;
            idx += count[bits];
        }

        symbols.assign(idx, 0);
        std::array<int, MAX_BITS + 1> nextOff = firstSymbol;
        for (int sym = 0; sym < numSymbols; ++sym) {
            int len = lengths[sym];
            if (len > 0) {
                symbols[nextOff[len]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    bool decode(BitReader& br, uint16_t& sym) const {
        int code = 0;
        for (int bits = 1; bits <= MAX_BITS; ++bits) {
            uint32_t b = 0;
            if (!br.readBits(1, b)) return false;
            code = (code << 1) | static_cast<int>(b);
            int delta = code - firstCode[bits];
            if (delta >= 0 && delta < count[bits]) {
                sym = symbols[firstSymbol[bits] + delta];
                return true;
            }
        }
        return false;
    }
};

static const uint16_t kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t kCodeLenOrder[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

bool BuildFixedTrees(HuffmanTree& litLen, HuffmanTree& dist) {
    uint8_t litLengths[288];
    for (int i = 0; i <= 143; ++i) litLengths[i] = 8;
    for (int i = 144; i <= 255; ++i) litLengths[i] = 9;
    for (int i = 256; i <= 279; ++i) litLengths[i] = 7;
    for (int i = 280; i <= 287; ++i) litLengths[i] = 8;
    uint8_t distLengths[32];
    for (int i = 0; i < 32; ++i) distLengths[i] = 5;
    return litLen.build(litLengths, 288) && dist.build(distLengths, 32);
}

bool DecodeDynamicTrees(BitReader& br, HuffmanTree& litLen, HuffmanTree& dist) {
    uint32_t hlit = 0, hdist = 0, hclen = 0;
    if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen)) return false;
    int numLit = static_cast<int>(hlit) + 257;
    int numDist = static_cast<int>(hdist) + 1;
    int numCodeLen = static_cast<int>(hclen) + 4;
    if (numLit > 286 || numDist > 30) return false;

    uint8_t codeLenLengths[19] = {};
    for (int i = 0; i < numCodeLen; ++i) {
        uint32_t v = 0;
        if (!br.readBits(3, v)) return false;
        codeLenLengths[kCodeLenOrder[i]] = static_cast<uint8_t>(v);
    }

    HuffmanTree codeLenTree;
    if (!codeLenTree.build(codeLenLengths, 19)) return false;

    std::vector<uint8_t> lengths(numLit + numDist, 0);
    int i = 0;
    while (i < numLit + numDist) {
        uint16_t sym = 0;
        if (!codeLenTree.decode(br, sym)) return false;
        if (sym < 16) {
            lengths[i++] = static_cast<uint8_t>(sym);
        } else if (sym == 16) {
            if (i == 0) return false;
            uint32_t rep = 0;
            if (!br.readBits(2, rep)) return false;
            int count = static_cast<int>(rep) + 3;
            uint8_t prev = lengths[i - 1];
            if (i + count > numLit + numDist) return false;
            while (count-- > 0) lengths[i++] = prev;
        } else if (sym == 17) {
            uint32_t rep = 0;
            if (!br.readBits(3, rep)) return false;
            int count = static_cast<int>(rep) + 3;
            if (i + count > numLit + numDist) return false;
            while (count-- > 0) lengths[i++] = 0;
        } else if (sym == 18) {
            uint32_t rep = 0;
            if (!br.readBits(7, rep)) return false;
            int count = static_cast<int>(rep) + 11;
            if (i + count > numLit + numDist) return false;
            while (count-- > 0) lengths[i++] = 0;
        } else {
            return false;
        }
    }

    return litLen.build(lengths.data(), numLit) && dist.build(lengths.data() + numLit, numDist);
}

} // namespace

bool InflateRaw(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput) {
    if (!src || srcLen == 0) return false;
    BitReader br{src, srcLen, 0, 0, 0};

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) return false;

        if (btype == 0) {
            br.alignByte();
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
            if (!br.readByteAligned(b0) || !br.readByteAligned(b1) ||
                !br.readByteAligned(b2) || !br.readByteAligned(b3)) return false;
            uint16_t len = static_cast<uint16_t>(b0 | (b1 << 8));
            uint16_t nlen = static_cast<uint16_t>(b2 | (b3 << 8));
            if (static_cast<uint16_t>(len ^ 0xFFFF) != nlen) return false;
            if (out.size() + len > maxOutput) return false;
            size_t start = out.size();
            out.resize(start + len);
            for (uint16_t i = 0; i < len; ++i) {
                if (!br.readByteAligned(out[start + i])) return false;
            }
        } else if (btype == 1 || btype == 2) {
            HuffmanTree litLen, dist;
            if (btype == 1) {
                if (!BuildFixedTrees(litLen, dist)) return false;
            } else {
                if (!DecodeDynamicTrees(br, litLen, dist)) return false;
            }

            for (;;) {
                uint16_t sym = 0;
                if (!litLen.decode(br, sym)) return false;
                if (sym < 256) {
                    if (out.size() >= maxOutput) return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else if (sym <= 285) {
                    int lenIdx = sym - 257;
                    uint32_t extra = 0;
                    if (!br.readBits(kLenExtra[lenIdx], extra)) return false;
                    size_t length = static_cast<size_t>(kLenBase[lenIdx]) + extra;

                    uint16_t distSym = 0;
                    if (!dist.decode(br, distSym) || distSym >= 30) return false;
                    uint32_t distExtra = 0;
                    if (!br.readBits(kDistExtra[distSym], distExtra)) return false;
                    size_t distance = static_cast<size_t>(kDistBase[distSym]) + distExtra;

                    if (distance == 0 || distance > out.size()) return false;
                    if (out.size() + length > maxOutput) return false;

                    size_t dstPos = out.size();
                    out.resize(dstPos + length);
                    for (size_t k = 0; k < length; ++k) {
                        out[dstPos + k] = out[dstPos + k - distance];
                    }
                } else {
                    return false;
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    return true;
}

bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput) {
    if (!src || srcLen < 6) return false;
    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0F) != 8) return false;
    if (((static_cast<uint16_t>(cmf) << 8) | flg) % 31 != 0) return false;
    size_t offset = 2;
    if (flg & 0x20) {
        if (srcLen < 10) return false;
        offset += 4; // FDICT
    }
    return InflateRaw(src + offset, srcLen - offset, out, maxOutput);
}

bool InflateAuto(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutput) {
    if (!src || srcLen < 2) return false;
    if ((src[0] & 0x0F) == 8 && (((static_cast<uint16_t>(src[0]) << 8) | src[1]) % 31 == 0)) {
        if (InflateZlib(src, srcLen, out, maxOutput)) return true;
        out.clear();
    }
    return InflateRaw(src, srcLen, out, maxOutput);
}

} // namespace bpeek
