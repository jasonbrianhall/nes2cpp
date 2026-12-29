#ifndef PNG_WRITER_HPP
#define PNG_WRITER_HPP

// A small PNG writer for screenshots (F12): 8-bit RGB, no zlib needed.
// Each row gets the PNG filter that suits it best, and the picture is packed
// with deflate (fixed Huffman codes, LZ77 matches), so a game screen comes to
// a few KB. writePNG(path, w, h, rgb): rgb is w*h*3 bytes, rows top down.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace png_writer {

class BitWriter
{
public:
    std::vector<uint8_t>& out;
    uint32_t bits = 0;
    int count = 0;
    explicit BitWriter(std::vector<uint8_t>& o) : out(o) {}
    // n bits, least significant first (deflate's extra bits and headers)
    void put(uint32_t v, int n)
    {
        bits |= v << count;
        count += n;
        while (count >= 8) { out.push_back((uint8_t)bits); bits >>= 8; count -= 8; }
    }
    // a Huffman code of n bits, most significant first
    void code(uint32_t c, int n)
    {
        uint32_t r = 0;
        for (int i = 0; i < n; i++) r |= ((c >> i) & 1) << (n - 1 - i);
        put(r, n);
    }
    void flush() { if (count > 0) { out.push_back((uint8_t)bits); bits = 0; count = 0; } }
};

inline void literal(BitWriter& bw, int v)
{
    if (v < 144) bw.code(0x30 + v, 8);
    else if (v < 256) bw.code(0x190 + v - 144, 9);
    else if (v < 280) bw.code(v - 256, 7);
    else bw.code(0xC0 + v - 280, 8);
}

inline void match(BitWriter& bw, int len, int dist)
{
    static const int lenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int lenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                     3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int distBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                     257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                     8193, 12289, 16385, 24577};
    static const int distExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                      7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    int l = 28;
    while (lenBase[l] > len) l--;
    literal(bw, 257 + l);
    if (lenExtra[l]) bw.put(len - lenBase[l], lenExtra[l]);
    int d = 29;
    while (distBase[d] > dist) d--;
    bw.code(d, 5);
    if (distExtra[d]) bw.put(dist - distBase[d], distExtra[d]);
}

// zlib stream of data: one deflate block with the fixed codes
inline void zlibCompress(const std::vector<uint8_t>& data, std::vector<uint8_t>& out)
{
    out.push_back(0x78);
    out.push_back(0x01);
    BitWriter bw(out);
    bw.put(1, 1);   // last block
    bw.put(1, 2);   // fixed Huffman codes
    const int n = (int)data.size();
    const int HASH = 1 << 15, WINDOW = 32768, MAXLEN = 258, CHAIN = 48;
    std::vector<int> head(HASH, -1), prev(n > 0 ? n : 1, -1);
    auto hashAt = [&](int i) {
        return ((data[i] << 10) ^ (data[i + 1] << 5) ^ data[i + 2]) & (HASH - 1);
    };
    auto insert = [&](int i) {
        if (i + 2 >= n) return;
        int h = hashAt(i);
        prev[i] = head[h];
        head[h] = i;
    };
    int i = 0;
    while (i < n) {
        int bestLen = 0, bestDist = 0;
        if (i + 2 < n) {
            int cand = head[hashAt(i)];
            int maxLen = n - i < MAXLEN ? n - i : MAXLEN;
            for (int tries = 0; cand >= 0 && i - cand <= WINDOW && tries < CHAIN; tries++) {
                if (data[cand + bestLen] == data[i + bestLen]) {
                    int l = 0;
                    while (l < maxLen && data[cand + l] == data[i + l]) l++;
                    if (l > bestLen) { bestLen = l; bestDist = i - cand; if (l == maxLen) break; }
                }
                cand = prev[cand];
            }
        }
        if (bestLen >= 3) {
            match(bw, bestLen, bestDist);
            for (int k = 0; k < bestLen; k++) insert(i + k);
            i += bestLen;
        } else {
            literal(bw, data[i]);
            insert(i);
            i++;
        }
    }
    literal(bw, 256);   // end of block
    bw.flush();
    uint32_t a = 1, b = 0;
    for (uint8_t c : data) { a = (a + c) % 65521; b = (b + a) % 65521; }
    uint32_t adler = (b << 16) | a;
    for (int s = 24; s >= 0; s -= 8) out.push_back((uint8_t)(adler >> s));
}

inline uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0)
{
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t k = 0; k < 256; k++) {
            uint32_t c = k;
            for (int j = 0; j < 8; j++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[k] = c;
        }
        made = true;
    }
    crc = ~crc;
    for (size_t k = 0; k < n; k++) crc = table[(crc ^ p[k]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

inline void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& body)
{
    uint32_t len = (uint32_t)body.size();
    for (int s = 24; s >= 0; s -= 8) out.push_back((uint8_t)(len >> s));
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
    uint32_t crc = crc32(&out[start], out.size() - start);
    for (int s = 24; s >= 0; s -= 8) out.push_back((uint8_t)(crc >> s));
}

inline void put32(std::vector<uint8_t>& v, uint32_t x)
{
    for (int s = 24; s >= 0; s -= 8) v.push_back((uint8_t)(x >> s));
}

// The PNG file's bytes for a w x h RGB picture
inline std::vector<uint8_t> encodePNG(int w, int h, const uint8_t* rgb)
{
    const int stride = w * 3;
    std::vector<uint8_t> raw;
    raw.reserve((size_t)(stride + 1) * h);
    std::vector<uint8_t> line(stride), best(stride);
    for (int y = 0; y < h; y++) {
        const uint8_t* cur = rgb + (size_t)y * stride;
        const uint8_t* up = y > 0 ? cur - stride : nullptr;
        long bestScore = -1;
        int bestType = 0;
        for (int type = 0; type < 5; type++) {
            if (type >= 2 && !up && type != 4) continue;
            long score = 0;
            for (int x = 0; x < stride; x++) {
                int a = x >= 3 ? cur[x - 3] : 0, b = up ? up[x] : 0, c = (up && x >= 3) ? up[x - 3] : 0;
                int pred = 0;
                switch (type) {
                case 1: pred = a; break;
                case 2: pred = b; break;
                case 3: pred = (a + b) / 2; break;
                case 4: {
                    int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                    pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                    break;
                }
                }
                uint8_t v = (uint8_t)(cur[x] - pred);
                line[x] = v;
                score += v < 128 ? v : 256 - v;
            }
            if (bestScore < 0 || score < bestScore) { bestScore = score; bestType = type; best.swap(line); }
        }
        raw.push_back((uint8_t)bestType);
        raw.insert(raw.end(), best.begin(), best.end());
    }

    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    put32(ihdr, (uint32_t)w);
    put32(ihdr, (uint32_t)h);
    ihdr.push_back(8);   // bits per channel
    ihdr.push_back(2);   // RGB
    ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    chunk(out, "IHDR", ihdr);
    std::vector<uint8_t> idat;
    zlibCompress(raw, idat);
    chunk(out, "IDAT", idat);
    chunk(out, "IEND", std::vector<uint8_t>());
    return out;
}

} // namespace png_writer

// Write a w x h RGB picture (w*h*3 bytes, rows top down) to path
inline bool writePNG(const char* path, int w, int h, const uint8_t* rgb)
{
    std::vector<uint8_t> data = png_writer::encodePNG(w, h, rgb);
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (std::fclose(f) != 0) ok = false;
    return ok;
}

#endif // PNG_WRITER_HPP
