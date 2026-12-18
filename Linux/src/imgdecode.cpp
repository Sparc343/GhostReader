#include "imgdecode.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace gr {

namespace {

// =================================================================== inflate ==
// A compact zlib/deflate decoder (after the classic "puff" by Mark Adler).
struct BitIn {
    const uint8_t *p;
    size_t n, pos;
    uint32_t buf;
    int cnt;
    bool err;
    BitIn(const uint8_t *d, size_t sz) : p(d), n(sz), pos(0), buf(0), cnt(0), err(false) {}
    int bits(int need) {
        uint32_t v = buf;
        while (cnt < need) {
            if (pos >= n) {
                err = true;
                return 0;
            }
            v |= (uint32_t)p[pos++] << cnt;
            cnt += 8;
        }
        buf = v >> need;
        cnt -= need;
        return (int)(v & ((1u << need) - 1));
    }
};

struct Huff {
    short count[16];
    short symbol[320];
};

static int decodeSym(BitIn &s, const Huff &h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= s.bits(1);
        if (s.err) return -1;
        int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int construct(Huff &h, const short *length, int n) {
    for (int i = 0; i < 16; i++) h.count[i] = 0;
    for (int i = 0; i < n; i++) h.count[length[i]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h.count[len]);
    for (int i = 0; i < n; i++)
        if (length[i] != 0) h.symbol[offs[length[i]]++] = (short)i;
    return left;
}

static const short kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const short kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const short kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const short kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static bool codes(BitIn &s, std::vector<uint8_t> &out, const Huff &lc, const Huff &dc, size_t maxOut) {
    for (;;) {
        int sym = decodeSym(s, lc);
        if (sym < 0) return false;
        if (sym < 256) {
            if (out.size() >= maxOut) return false;
            out.push_back((uint8_t)sym);
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            int len = kLenBase[sym] + s.bits(kLenExtra[sym]);
            int ds = decodeSym(s, dc);
            if (ds < 0 || ds >= 30) return false;
            size_t dist = (size_t)kDistBase[ds] + (size_t)s.bits(kDistExtra[ds]);
            if (s.err || dist > out.size() || out.size() + (size_t)len > maxOut) return false;
            size_t from = out.size() - dist;
            for (int i = 0; i < len; i++) out.push_back(out[from + (size_t)i]);
        }
    }
}

static bool inflateRaw(BitIn &s, std::vector<uint8_t> &out, size_t maxOut) {
    int last;
    do {
        last = s.bits(1);
        int type = s.bits(2);
        if (s.err) return false;
        if (type == 0) {
            s.buf = 0;
            s.cnt = 0;
            if (s.pos + 4 > s.n) return false;
            unsigned len = s.p[s.pos] | (s.p[s.pos + 1] << 8), nlen = s.p[s.pos + 2] | (s.p[s.pos + 3] << 8);
            s.pos += 4;
            if (len != (~nlen & 0xFFFF) || s.pos + len > s.n || out.size() + len > maxOut) return false;
            out.insert(out.end(), s.p + s.pos, s.p + s.pos + len);
            s.pos += len;
        } else if (type == 1) {
            static Huff lc, dc;
            static bool built = false;
            if (!built) {
                short l[288];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                construct(lc, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                construct(dc, l, 30);
                built = true;
            }
            if (!codes(s, out, lc, dc, maxOut)) return false;
        } else if (type == 2) {
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int nlen = s.bits(5) + 257, ndist = s.bits(5) + 1, ncode = s.bits(4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return false;
            short lengths[320];
            int idx;
            for (idx = 0; idx < ncode; idx++) lengths[order[idx]] = (short)s.bits(3);
            for (; idx < 19; idx++) lengths[order[idx]] = 0;
            Huff lencode, lc, dc;
            if (construct(lencode, lengths, 19) != 0) return false;
            idx = 0;
            while (idx < nlen + ndist) {
                int sym = decodeSym(s, lencode);
                if (sym < 0) return false;
                if (sym < 16) {
                    lengths[idx++] = (short)sym;
                } else {
                    int len = 0, rep;
                    if (sym == 16) {
                        if (idx == 0) return false;
                        len = lengths[idx - 1];
                        rep = 3 + s.bits(2);
                    } else if (sym == 17) {
                        rep = 3 + s.bits(3);
                    } else {
                        rep = 11 + s.bits(7);
                    }
                    if (idx + rep > nlen + ndist) return false;
                    while (rep--) lengths[idx++] = (short)len;
                }
            }
            if (lengths[256] == 0) return false;
            int e = construct(lc, lengths, nlen);
            if (e < 0 || (e > 0 && nlen - lc.count[0] != 1)) return false;
            e = construct(dc, lengths + nlen, ndist);
            if (e < 0 || (e > 0 && ndist - dc.count[0] != 1)) return false;
            if (!codes(s, out, lc, dc, maxOut)) return false;
        } else {
            return false;
        }
    } while (!last);
    return true;
}

static bool zlibInflate(const uint8_t *d, size_t n, std::vector<uint8_t> &out, size_t maxOut) {
    if (n < 2) return false;
    BitIn s(d + 2, n - 2);
    out.reserve(std::min(maxOut, n * 4));
    return inflateRaw(s, out, maxOut);
}

// ====================================================================== PNG ==
static inline uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static bool decodePNG(const uint8_t *d, size_t n, Image &img) {
    if (n < 33 || std::memcmp(d, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
    size_t p = 8;
    int w = 0, h = 0, depth = 0, ctype = 0, interlace = 0;
    std::vector<uint8_t> idat, plte, trns;
    bool haveHdr = false;
    while (p + 12 <= n) {
        uint32_t len = rd32(d + p);
        const uint8_t *tag = d + p + 4;
        if ((size_t)len > n - p - 12) break;
        const uint8_t *cd = d + p + 8;
        if (!std::memcmp(tag, "IHDR", 4) && len >= 13) {
            w = (int)rd32(cd);
            h = (int)rd32(cd + 4);
            depth = cd[8];
            ctype = cd[9];
            interlace = cd[12];
            haveHdr = true;
        } else if (!std::memcmp(tag, "PLTE", 4)) {
            plte.assign(cd, cd + len);
        } else if (!std::memcmp(tag, "tRNS", 4)) {
            trns.assign(cd, cd + len);
        } else if (!std::memcmp(tag, "IDAT", 4)) {
            idat.insert(idat.end(), cd, cd + len);
        } else if (!std::memcmp(tag, "IEND", 4)) {
            break;
        }
        p += 12 + (size_t)len;
    }
    if (!haveHdr || w <= 0 || h <= 0 || (long long)w * h > kMaxImagePixels) return false;
    int chans;
    switch (ctype) {
        case 0: chans = 1; break;
        case 2: chans = 3; break;
        case 3: chans = 1; break;
        case 4: chans = 2; break;
        case 6: chans = 4; break;
        default: return false;
    }
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) return false;
    if (ctype == 3 && plte.empty()) return false;
    const int bpp = std::max(1, chans * depth / 8);  // bytes per pixel for filtering
    const long long maxRaw = (long long)h * ((long long)w * chans * depth / 8 + 8) + (long long)h * 8 + 64;
    std::vector<uint8_t> raw;
    if (!zlibInflate(idat.data(), idat.size(), raw, (size_t)std::min<long long>(maxRaw, 1LL << 31))) {
        if (raw.empty()) return false;  // truncated files: show what was decoded
    }
    img.w = w;
    img.h = h;
    img.rgba.assign((size_t)w * (size_t)h * 4, 0);

    struct Pass {
        int x0, y0, dx, dy;
    };
    static const Pass adam[7] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    const Pass one = {0, 0, 1, 1};
    size_t pos = 0;
    int passes = interlace ? 7 : 1;
    std::vector<uint8_t> prev, cur;
    for (int pi = 0; pi < passes; pi++) {
        const Pass &ps = interlace ? adam[pi] : one;
        int pw = (w - ps.x0 + ps.dx - 1) / ps.dx, ph = (h - ps.y0 + ps.dy - 1) / ps.dy;
        if (pw <= 0 || ph <= 0) continue;
        size_t stride = ((size_t)pw * chans * depth + 7) / 8;
        prev.assign(stride, 0);
        cur.assign(stride, 0);
        for (int y = 0; y < ph; y++) {
            if (pos + 1 + stride > raw.size()) {
                pi = passes;  // out of data: leave the rest transparent/black
                break;
            }
            int ft = raw[pos++];
            const uint8_t *src = &raw[pos];
            pos += stride;
            switch (ft) {
                case 0:
                    std::memcpy(cur.data(), src, stride);
                    break;
                case 1:
                    for (size_t i = 0; i < stride; i++) cur[i] = (uint8_t)(src[i] + (i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0));
                    break;
                case 2:
                    for (size_t i = 0; i < stride; i++) cur[i] = (uint8_t)(src[i] + prev[i]);
                    break;
                case 3:
                    for (size_t i = 0; i < stride; i++) {
                        int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0;
                        cur[i] = (uint8_t)(src[i] + ((a + prev[i]) >> 1));
                    }
                    break;
                case 4:
                    for (size_t i = 0; i < stride; i++) {
                        int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0, b = prev[i], c = i >= (size_t)bpp ? prev[i - (size_t)bpp] : 0;
                        int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
                        int pr = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                        cur[i] = (uint8_t)(src[i] + pr);
                    }
                    break;
                default:
                    std::memcpy(cur.data(), src, stride);
                    break;
            }
            // unpack the row into RGBA
            for (int x = 0; x < pw; x++) {
                int s[4] = {0, 0, 0, 0};  // samples (scaled to 8 bits unless palette)
                int raw16[4] = {0, 0, 0, 0};
                for (int c = 0; c < chans; c++) {
                    int v;
                    if (depth == 8) {
                        v = cur[(size_t)x * chans + c];
                        raw16[c] = v;
                    } else if (depth == 16) {
                        size_t o = ((size_t)x * chans + c) * 2;
                        v = cur[o];
                        raw16[c] = (cur[o] << 8) | cur[o + 1];
                    } else {
                        size_t bit = ((size_t)x * chans + c) * depth;
                        int val = (cur[bit >> 3] >> (8 - depth - (int)(bit & 7))) & ((1 << depth) - 1);
                        raw16[c] = val;
                        v = (ctype == 3) ? val : val * 255 / ((1 << depth) - 1);
                    }
                    s[c] = v;
                }
                uint8_t *o = &img.rgba[((size_t)(ps.y0 + y * ps.dy) * (size_t)w + (size_t)(ps.x0 + x * ps.dx)) * 4];
                switch (ctype) {
                    case 0: {
                        o[0] = o[1] = o[2] = (uint8_t)s[0];
                        o[3] = 255;
                        if (trns.size() >= 2 && raw16[0] == (int)((trns[0] << 8) | trns[1])) o[3] = 0;
                        break;
                    }
                    case 2: {
                        o[0] = (uint8_t)s[0];
                        o[1] = (uint8_t)s[1];
                        o[2] = (uint8_t)s[2];
                        o[3] = 255;
                        if (trns.size() >= 6 && raw16[0] == (int)((trns[0] << 8) | trns[1]) &&
                            raw16[1] == (int)((trns[2] << 8) | trns[3]) && raw16[2] == (int)((trns[4] << 8) | trns[5]))
                            o[3] = 0;
                        break;
                    }
                    case 3: {
                        size_t pi3 = (size_t)s[0];
                        if (pi3 * 3 + 2 < plte.size()) {
                            o[0] = plte[pi3 * 3];
                            o[1] = plte[pi3 * 3 + 1];
                            o[2] = plte[pi3 * 3 + 2];
                        }
                        o[3] = pi3 < trns.size() ? trns[pi3] : 255;
                        break;
                    }
                    case 4:
                        o[0] = o[1] = o[2] = (uint8_t)s[0];
                        o[3] = (uint8_t)s[1];
                        break;
                    case 6:
                        o[0] = (uint8_t)s[0];
                        o[1] = (uint8_t)s[1];
                        o[2] = (uint8_t)s[2];
                        o[3] = (uint8_t)s[3];
                        break;
                }
            }
            prev.swap(cur);
        }
    }
    return true;
}

// ===================================================================== JPEG ==
static const uint8_t kZig[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                 41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

struct JHuff {
    bool ok = false;
    uint8_t bits[17];
    uint8_t vals[256];
    int mincode[17], maxcode[18], valptr[17];
    uint16_t fast[512];  // (len << 8) | symbol for codes of up to 9 bits, 0 = use the slow path
    void build() {
        int code = 0, k = 0;
        std::memset(fast, 0, sizeof fast);
        for (int l = 1; l <= 16; l++) {
            valptr[l] = k;
            mincode[l] = code;
            for (int i = 0; i < bits[l]; i++, k++, code++) {
                if (l <= 9 && k < 256) {
                    int base = code << (9 - l);
                    for (int f = 0; f < (1 << (9 - l)) && base + f < 512; f++) fast[base + f] = (uint16_t)((l << 8) | vals[k]);
                }
            }
            maxcode[l] = bits[l] ? code - 1 : -1;
            code <<= 1;
        }
        maxcode[17] = 0x7fffffff;
        ok = true;
    }
};

struct JComp {
    int id = 0, h = 1, v = 1, tq = 0, td = 0, ta = 0;
    int bw = 0, bh = 0;  // blocks across / down, padded to whole MCUs
    int pred = 0;
    std::vector<int16_t> coef;  // bw*bh*64, natural order
    std::vector<uint8_t> plane;  // bw*8 x bh*8
};

struct JPEG {
    const uint8_t *d;
    size_t n, pos;
    int width = 0, height = 0, ncomp = 0, maxH = 1, maxV = 1, mcusX = 0, mcusY = 0;
    bool progressive = false;
    int adobe = -1;  // Adobe transform flag, -1 = no Adobe marker
    int restartInterval = 0;
    uint16_t qt[4][64];
    bool haveQt[4] = {false, false, false, false};
    JHuff hdc[4], hac[4];
    JComp comp[4];

    // bit reader
    uint32_t bitBuf = 0;
    int bitCnt = 0;
    bool hitMarker = false;
    int eobrun = 0;

    void resetBits() {
        bitBuf = 0;
        bitCnt = 0;
        hitMarker = false;
    }
    void fill() {
        while (bitCnt <= 24) {
            int b = 0;
            if (!hitMarker && pos < n) {
                b = d[pos];
                if (b == 0xFF) {
                    int b2 = pos + 1 < n ? d[pos + 1] : 0xD9;
                    if (b2 == 0) {
                        pos += 2;
                    } else {
                        hitMarker = true;  // a marker: feed zeros until the scan decoder resynchronizes
                        b = 0;
                    }
                } else {
                    pos++;
                }
            } else {
                hitMarker = true;
                b = 0;
            }
            bitBuf |= (uint32_t)b << (24 - bitCnt);
            bitCnt += 8;
        }
    }
    int getBits(int k) {
        if (k == 0) return 0;
        if (bitCnt < k) fill();
        int v = (int)(bitBuf >> (32 - k));
        bitBuf <<= k;
        bitCnt -= k;
        return v;
    }
    int getBit() { return getBits(1); }
    static int extend(int v, int t) { return v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }
    int decode(const JHuff &h) {
        if (bitCnt < 16) fill();
        int look = (int)(bitBuf >> 23);
        uint16_t f = h.fast[look];
        if (f) {
            int l = f >> 8;
            bitBuf <<= l;
            bitCnt -= l;
            return f & 255;
        }
        int code = 0;
        for (int l = 1; l <= 16; l++) {
            code = (code << 1) | getBit();
            if (h.maxcode[l] >= 0 && code <= h.maxcode[l] && code >= h.mincode[l]) {
                int idx = h.valptr[l] + code - h.mincode[l];
                return idx < 256 ? h.vals[idx] : 0;
            }
        }
        return 0;
    }

    void decodeBlock(JComp &c, int16_t *blk, int Ss, int Se, int Ah, int Al) {
        if (!progressive) {
            int t = decode(hdc[c.td]);
            int diff = t ? extend(getBits(t & 15), t & 15) : 0;
            c.pred += diff;
            blk[0] = (int16_t)c.pred;
            for (int k = 1; k < 64;) {
                int rs = decode(hac[c.ta]);
                int s = rs & 15, r = rs >> 4;
                if (s == 0) {
                    if (r == 15) {
                        k += 16;
                        continue;
                    }
                    break;
                }
                k += r;
                if (k > 63) break;
                blk[kZig[k]] = (int16_t)extend(getBits(s), s);
                k++;
            }
            return;
        }
        if (Ss == 0) {  // DC scan
            if (Ah == 0) {
                int t = decode(hdc[c.td]);
                int diff = t ? extend(getBits(t & 15), t & 15) : 0;
                c.pred += diff;
                blk[0] = (int16_t)(c.pred * (1 << Al));
            } else {
                if (getBit()) blk[0] |= (int16_t)(1 << Al);
            }
            return;
        }
        if (Ah == 0) {  // AC first
            if (eobrun > 0) {
                eobrun--;
                return;
            }
            for (int k = Ss; k <= Se;) {
                int rs = decode(hac[c.ta]);
                int s = rs & 15, r = rs >> 4;
                if (s == 0) {
                    if (r < 15) {
                        eobrun = (1 << r) - 1;
                        if (r) eobrun += getBits(r);
                        break;
                    }
                    k += 16;
                    continue;
                }
                k += r;
                if (k > 63) break;
                blk[kZig[k]] = (int16_t)(extend(getBits(s), s) * (1 << Al));
                k++;
            }
            return;
        }
        // AC refinement
        const int p1 = 1 << Al, m1 = -(1 << Al);
        int k = Ss;
        if (eobrun <= 0) {
            for (; k <= Se; k++) {
                int rs = decode(hac[c.ta]);
                int s = rs & 15, r = rs >> 4;
                if (s == 0) {
                    if (r < 15) {
                        eobrun = (1 << r);
                        if (r) eobrun += getBits(r);
                        break;
                    }
                } else {
                    s = getBit() ? p1 : m1;
                }
                while (k <= Se) {
                    int16_t *cf = &blk[kZig[k]];
                    if (*cf != 0) {
                        if (getBit()) {
                            if ((*cf & p1) == 0) *cf = (int16_t)(*cf + (*cf >= 0 ? p1 : m1));
                        }
                    } else {
                        if (--r < 0) break;
                    }
                    k++;
                }
                if (s && k <= Se) blk[kZig[k]] = (int16_t)s;
            }
        }
        if (eobrun > 0) {
            for (; k <= Se; k++) {
                int16_t *cf = &blk[kZig[k]];
                if (*cf != 0) {
                    if (getBit()) {
                        if ((*cf & p1) == 0) *cf = (int16_t)(*cf + (*cf >= 0 ? p1 : m1));
                    }
                }
            }
            eobrun--;
        }
    }

    bool scan() {
        // header already positioned after the SOS marker length
        int len = (d[pos] << 8) | d[pos + 1];
        if (pos + (size_t)len > n || len < 6) return false;
        int ns = d[pos + 2];
        if (ns < 1 || ns > 4 || len != 6 + 2 * ns) return false;
        int idx[4];
        for (int i = 0; i < ns; i++) {
            int cid = d[pos + 3 + 2 * i], tt = d[pos + 4 + 2 * i];
            idx[i] = -1;
            for (int c = 0; c < ncomp; c++)
                if (comp[c].id == cid) idx[i] = c;
            if (idx[i] < 0) return false;
            comp[idx[i]].td = (tt >> 4) & 3;
            comp[idx[i]].ta = tt & 3;
        }
        int Ss = d[pos + 3 + 2 * ns], Se = d[pos + 4 + 2 * ns], A = d[pos + 5 + 2 * ns];
        int Ah = A >> 4, Al = A & 15;
        if (!progressive) {
            Ss = 0;
            Se = 63;
            Ah = Al = 0;
        }
        if (Se > 63 || Ss > Se) return false;
        pos += (size_t)len;
        resetBits();
        eobrun = 0;
        for (int i = 0; i < ncomp; i++) comp[i].pred = 0;
        int rstCount = 0;
        long long total;
        int scanW = 0, scanH = 0;
        if (ns == 1) {
            JComp &c = comp[idx[0]];
            scanW = ((width * c.h + maxH - 1) / maxH + 7) / 8;
            scanH = ((height * c.v + maxV - 1) / maxV + 7) / 8;
            total = (long long)scanW * scanH;
        } else {
            total = (long long)mcusX * mcusY;
        }
        for (long long m = 0; m < total; m++) {
            if (restartInterval && m > 0 && m % restartInterval == 0) {
                // resynchronize at the RSTn marker
                bitBuf = 0;
                bitCnt = 0;
                hitMarker = false;
                while (pos + 1 < n && !(d[pos] == 0xFF && d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7)) {
                    if (d[pos] == 0xFF && d[pos + 1] != 0 && d[pos + 1] != 0xFF) break;  // some other marker: stop
                    pos++;
                }
                if (pos + 1 < n && d[pos] == 0xFF && d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7) pos += 2;
                for (int i = 0; i < ncomp; i++) comp[i].pred = 0;
                eobrun = 0;
                rstCount++;
            }
            if (ns == 1) {
                JComp &c = comp[idx[0]];
                int bx = (int)(m % scanW), by = (int)(m / scanW);
                decodeBlock(c, &c.coef[((size_t)by * c.bw + bx) * 64], Ss, Se, Ah, Al);
            } else {
                int mx = (int)(m % mcusX), my = (int)(m / mcusX);
                for (int i = 0; i < ns; i++) {
                    JComp &c = comp[idx[i]];
                    for (int v = 0; v < c.v; v++)
                        for (int h = 0; h < c.h; h++) {
                            int bx = mx * c.h + h, by = my * c.v + v;
                            decodeBlock(c, &c.coef[((size_t)by * c.bw + bx) * 64], Ss, Se, Ah, Al);
                        }
                }
            }
            if (hitMarker && bitCnt <= 0 && pos >= n) break;
        }
        // skip to the next marker
        while (pos + 1 < n && !(d[pos] == 0xFF && d[pos + 1] != 0 && !(d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7) && d[pos + 1] != 0xFF)) pos++;
        (void)rstCount;
        return true;
    }

    // ---- inverse DCT --------------------------------------------------------
    float T[8][8];
    void initIdct() {
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++) T[x][u] = (float)((u == 0 ? std::sqrt(0.5) : 1.0) * 0.5 * std::cos((2 * x + 1) * u * M_PI / 16.0));
    }
    void idct(const int16_t *blk, const uint16_t *q, uint8_t *out, int stride) {
        float F[64], tmp[64];
        bool acZero = true;
        for (int i = 0; i < 64; i++) {
            F[i] = (float)blk[i] * (float)q[i];
            if (i && blk[i]) acZero = false;
        }
        if (acZero) {
            int v = (int)std::lround(F[0] / 8.0f) + 128;
            v = v < 0 ? 0 : (v > 255 ? 255 : v);
            for (int y = 0; y < 8; y++) std::memset(out + (size_t)y * stride, v, 8);
            return;
        }
        for (int v = 0; v < 8; v++) {
            const float *f = &F[v * 8];
            for (int x = 0; x < 8; x++) {
                float s = 0;
                for (int u = 0; u < 8; u++) s += T[x][u] * f[u];
                tmp[v * 8 + x] = s;
            }
        }
        for (int x = 0; x < 8; x++)
            for (int y = 0; y < 8; y++) {
                float s = 0;
                for (int v = 0; v < 8; v++) s += T[y][v] * tmp[v * 8 + x];
                int iv = (int)std::lround(s) + 128;
                out[(size_t)y * stride + x] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
            }
    }
};

static bool decodeJPEG(const uint8_t *d, size_t n, Image &img) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    std::unique_ptr<JPEG> jp(new JPEG());
    JPEG &J = *jp;
    J.d = d;
    J.n = n;
    J.pos = 2;
    J.initIdct();
    bool gotFrame = false, gotScan = false;
    while (J.pos + 4 <= n) {
        if (d[J.pos] != 0xFF) {
            J.pos++;
            continue;
        }
        int mk = d[J.pos + 1];
        if (mk == 0xFF) {
            J.pos++;
            continue;
        }
        J.pos += 2;
        if (mk == 0xD8 || (mk >= 0xD0 && mk <= 0xD7) || mk == 0x01 || mk == 0) continue;
        if (mk == 0xD9) break;
        if (J.pos + 2 > n) break;
        size_t len = ((size_t)d[J.pos] << 8) | d[J.pos + 1];
        if (len < 2 || J.pos + len > n) break;
        const uint8_t *seg = d + J.pos + 2;
        size_t slen = len - 2;
        if (mk == 0xDB) {  // quantization tables
            size_t i = 0;
            while (i < slen) {
                int pq = seg[i] >> 4, tq = seg[i] & 15;
                i++;
                if (tq > 3) return false;
                for (int k = 0; k < 64; k++) {
                    if (pq) {
                        if (i + 2 > slen) return false;
                        J.qt[tq][kZig[k]] = (uint16_t)((seg[i] << 8) | seg[i + 1]);
                        i += 2;
                    } else {
                        if (i + 1 > slen) return false;
                        J.qt[tq][kZig[k]] = seg[i++];
                    }
                }
                J.haveQt[tq] = true;
            }
            J.pos += len;
        } else if (mk == 0xC4) {  // Huffman tables
            size_t i = 0;
            while (i + 17 <= slen) {
                int tc = seg[i] >> 4, th = seg[i] & 15;
                if (th > 3 || tc > 1) return false;
                JHuff &h = tc ? J.hac[th] : J.hdc[th];
                h.bits[0] = 0;
                int total = 0;
                for (int k = 1; k <= 16; k++) {
                    h.bits[k] = seg[i + (size_t)k];
                    total += h.bits[k];
                }
                i += 17;
                if (total > 256 || i + (size_t)total > slen) return false;
                std::memcpy(h.vals, seg + i, (size_t)total);
                i += (size_t)total;
                h.build();
            }
            J.pos += len;
        } else if (mk == 0xC0 || mk == 0xC1 || mk == 0xC2) {
            if (slen < 6 || gotFrame) return false;
            J.progressive = (mk == 0xC2);
            if (seg[0] != 8) return false;
            J.height = (seg[1] << 8) | seg[2];
            J.width = (seg[3] << 8) | seg[4];
            J.ncomp = seg[5];
            if (J.width <= 0 || J.height <= 0 || (long long)J.width * J.height > kMaxImagePixels) return false;
            if ((J.ncomp != 1 && J.ncomp != 3 && J.ncomp != 4) || slen < 6 + 3 * (size_t)J.ncomp) return false;
            for (int i = 0; i < J.ncomp; i++) {
                JComp &c = J.comp[i];
                c.id = seg[6 + 3 * i];
                c.h = seg[7 + 3 * i] >> 4;
                c.v = seg[7 + 3 * i] & 15;
                c.tq = seg[8 + 3 * i] & 3;
                if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4) return false;
                J.maxH = std::max(J.maxH, c.h);
                J.maxV = std::max(J.maxV, c.v);
            }
            J.mcusX = (J.width + 8 * J.maxH - 1) / (8 * J.maxH);
            J.mcusY = (J.height + 8 * J.maxV - 1) / (8 * J.maxV);
            for (int i = 0; i < J.ncomp; i++) {
                JComp &c = J.comp[i];
                c.bw = J.mcusX * c.h;
                c.bh = J.mcusY * c.v;
                c.coef.assign((size_t)c.bw * c.bh * 64, 0);
            }
            gotFrame = true;
            J.pos += len;
        } else if (mk == 0xC3 || (mk >= 0xC5 && mk <= 0xCF && mk != 0xC8 && mk != 0xCC)) {
            return false;  // lossless / arithmetic coding: not supported
        } else if (mk == 0xDD) {
            if (slen >= 2) J.restartInterval = (seg[0] << 8) | seg[1];
            J.pos += len;
        } else if (mk == 0xEE) {  // Adobe
            if (slen >= 12 && std::memcmp(seg, "Adobe", 5) == 0) J.adobe = seg[11];
            J.pos += len;
        } else if (mk == 0xDA) {
            if (!gotFrame) return false;
            if (!J.scan()) break;
            gotScan = true;
        } else {
            J.pos += len;
        }
    }
    if (!gotFrame || !gotScan) return false;

    // dequantize + IDCT into planes
    for (int i = 0; i < J.ncomp; i++) {
        JComp &c = J.comp[i];
        if (!J.haveQt[c.tq]) return false;
        c.plane.assign((size_t)c.bw * 8 * (size_t)c.bh * 8, 0);
        int stride = c.bw * 8;
        for (int by = 0; by < c.bh; by++)
            for (int bx = 0; bx < c.bw; bx++)
                J.idct(&c.coef[((size_t)by * c.bw + bx) * 64], J.qt[c.tq], &c.plane[(size_t)by * 8 * stride + (size_t)bx * 8], stride);
        std::vector<int16_t>().swap(c.coef);
    }
    const int W = J.width, H = J.height;
    img.w = W;
    img.h = H;
    img.rgba.assign((size_t)W * H * 4, 255);
    // sample component i at output pixel (x, y): bilinear for subsampled planes
    auto sample = [&](int i, int x, int y, std::vector<float> *) -> float {
        const JComp &c = J.comp[i];
        int stride = c.bw * 8, ph = c.bh * 8;
        if (c.h == J.maxH && c.v == J.maxV) return (float)c.plane[(size_t)y * stride + x];
        float fx = ((float)x + 0.5f) * c.h / J.maxH - 0.5f, fy = ((float)y + 0.5f) * c.v / J.maxV - 0.5f;
        int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
        float ax = fx - x0, ay = fy - y0;
        int cw = std::min(stride, (W * c.h + J.maxH - 1) / J.maxH), chh = std::min(ph, (H * c.v + J.maxV - 1) / J.maxV);
        int xa = std::max(0, std::min(cw - 1, x0)), xb = std::max(0, std::min(cw - 1, x0 + 1));
        int ya = std::max(0, std::min(chh - 1, y0)), yb = std::max(0, std::min(chh - 1, y0 + 1));
        float p00 = c.plane[(size_t)ya * stride + xa], p10 = c.plane[(size_t)ya * stride + xb];
        float p01 = c.plane[(size_t)yb * stride + xa], p11 = c.plane[(size_t)yb * stride + xb];
        return (p00 * (1 - ax) + p10 * ax) * (1 - ay) + (p01 * (1 - ax) + p11 * ax) * ay;
    };
    auto clamp8 = [](float v) -> uint8_t { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : (int)(v + 0.5f))); };
    for (int y = 0; y < H; y++) {
        uint8_t *row = &img.rgba[(size_t)y * W * 4];
        for (int x = 0; x < W; x++) {
            uint8_t *o = row + (size_t)x * 4;
            if (J.ncomp == 1) {
                o[0] = o[1] = o[2] = (uint8_t)sample(0, x, y, NULL);
            } else if (J.ncomp == 3) {
                float Y = sample(0, x, y, NULL), Cb = sample(1, x, y, NULL), Cr = sample(2, x, y, NULL);
                if (J.adobe == 0) {  // plain RGB
                    o[0] = clamp8(Y);
                    o[1] = clamp8(Cb);
                    o[2] = clamp8(Cr);
                } else {
                    o[0] = clamp8(Y + 1.402f * (Cr - 128));
                    o[1] = clamp8(Y - 0.344136f * (Cb - 128) - 0.714136f * (Cr - 128));
                    o[2] = clamp8(Y + 1.772f * (Cb - 128));
                }
            } else {
                float c0 = sample(0, x, y, NULL), c1 = sample(1, x, y, NULL), c2 = sample(2, x, y, NULL), k = sample(3, x, y, NULL);
                if (J.adobe == 2) {
                    float r = c0 + 1.402f * (c2 - 128), g = c0 - 0.344136f * (c1 - 128) - 0.714136f * (c2 - 128), b = c0 + 1.772f * (c1 - 128);
                    c0 = 255.f - std::max(0.f, std::min(255.f, r));  // YCCK -> CMYK, as libjpeg does
                    c1 = 255.f - std::max(0.f, std::min(255.f, g));
                    c2 = 255.f - std::max(0.f, std::min(255.f, b));
                }
                if (J.adobe >= 0) {  // Adobe stores CMYK inverted
                    o[0] = clamp8(c0 * k / 255.f);
                    o[1] = clamp8(c1 * k / 255.f);
                    o[2] = clamp8(c2 * k / 255.f);
                } else {
                    o[0] = clamp8((255.f - c0) * (255.f - k) / 255.f);
                    o[1] = clamp8((255.f - c1) * (255.f - k) / 255.f);
                    o[2] = clamp8((255.f - c2) * (255.f - k) / 255.f);
                }
            }
            o[3] = 255;
        }
    }
    return true;
}

// ====================================================================== GIF ==
static bool decodeGIF(const uint8_t *d, size_t n, Image &img) {
    if (n < 13 || (std::memcmp(d, "GIF87a", 6) != 0 && std::memcmp(d, "GIF89a", 6) != 0)) return false;
    int sw = d[6] | (d[7] << 8), sh = d[8] | (d[9] << 8);
    if (sw <= 0 || sh <= 0 || (long long)sw * sh > kMaxImagePixels) return false;
    int flags = d[10];
    size_t p = 13;
    std::vector<uint8_t> gct;
    if (flags & 0x80) {
        size_t sz = 3u << ((flags & 7) + 1);
        if (p + sz > n) return false;
        gct.assign(d + p, d + p + sz);
        p += sz;
    }
    int transparent = -1;
    while (p < n) {
        int b = d[p++];
        if (b == 0x21) {  // extension
            if (p >= n) return false;
            int label = d[p++];
            if (label == 0xF9 && p + 5 < n && d[p] >= 4) {
                if (d[p + 1] & 1) transparent = d[p + 4];
                else transparent = -1;
            }
            while (p < n) {  // skip sub-blocks
                int sz = d[p++];
                if (sz == 0) break;
                p += (size_t)sz;
            }
        } else if (b == 0x2C) {  // image
            if (p + 9 > n) return false;
            int ix = d[p] | (d[p + 1] << 8), iy = d[p + 2] | (d[p + 3] << 8), iw = d[p + 4] | (d[p + 5] << 8), ih = d[p + 6] | (d[p + 7] << 8);
            int lf = d[p + 8];
            p += 9;
            std::vector<uint8_t> pal = gct;
            if (lf & 0x80) {
                size_t sz = 3u << ((lf & 7) + 1);
                if (p + sz > n) return false;
                pal.assign(d + p, d + p + sz);
                p += sz;
            }
            bool interlaced = (lf & 0x40) != 0;
            if (p >= n || iw <= 0 || ih <= 0) return false;
            int minCode = d[p++];
            if (minCode < 2 || minCode > 11) return false;
            std::vector<uint8_t> data;
            while (p < n) {
                int sz = d[p++];
                if (sz == 0) break;
                if (p + (size_t)sz > n) sz = (int)(n - p);
                data.insert(data.end(), d + p, d + p + sz);
                p += (size_t)sz;
            }
            // LZW
            std::vector<uint8_t> px((size_t)iw * ih, 0);
            const int clear = 1 << minCode, eoi = clear + 1;
            std::vector<short> prefix(4096);
            std::vector<uint8_t> suffix(4096), stack(4097);
            int codeSize = minCode + 1, next = eoi + 1, old = -1;
            uint32_t bits = 0;
            int nbits = 0;
            size_t dp = 0, out = 0;
            for (int i = 0; i < clear; i++) suffix[(size_t)i] = (uint8_t)i;
            uint8_t first = 0;
            while (out < px.size()) {
                while (nbits < codeSize && dp < data.size()) {
                    bits |= (uint32_t)data[dp++] << nbits;
                    nbits += 8;
                }
                if (nbits < codeSize) break;
                int code = (int)(bits & ((1u << codeSize) - 1));
                bits >>= codeSize;
                nbits -= codeSize;
                if (code == clear) {
                    codeSize = minCode + 1;
                    next = eoi + 1;
                    old = -1;
                    continue;
                }
                if (code == eoi) break;
                int sp = 0;
                int cur = code;
                if (old == -1) {
                    if (code >= clear) break;
                    px[out++] = (uint8_t)code;
                    first = (uint8_t)code;
                    old = code;
                    continue;
                }
                if (code >= next) {
                    if (code > next) break;
                    stack[(size_t)sp++] = first;
                    cur = old;
                }
                while (cur >= clear) {
                    if (sp >= 4096) return false;
                    stack[(size_t)sp++] = suffix[(size_t)cur];
                    cur = prefix[(size_t)cur];
                }
                first = suffix[(size_t)cur];
                stack[(size_t)sp++] = first;
                while (sp > 0 && out < px.size()) px[out++] = stack[(size_t)--sp];
                if (next < 4096) {
                    prefix[(size_t)next] = (short)old;
                    suffix[(size_t)next] = first;
                    next++;
                    if (next == (1 << codeSize) && codeSize < 12) codeSize++;
                }
                old = code;
            }
            img.w = sw;
            img.h = sh;
            img.rgba.assign((size_t)sw * sh * 4, 0);
            // de-interlace rows
            std::vector<int> rowMap((size_t)ih);
            if (interlaced) {
                int r = 0;
                static const int start[4] = {0, 4, 2, 1}, step[4] = {8, 8, 4, 2};
                for (int pass = 0; pass < 4; pass++)
                    for (int y = start[pass]; y < ih; y += step[pass]) rowMap[(size_t)r++] = y;
            } else {
                for (int y = 0; y < ih; y++) rowMap[(size_t)y] = y;
            }
            for (int r = 0; r < ih; r++) {
                int y = rowMap[(size_t)r] + iy;
                if (y < 0 || y >= sh) continue;
                for (int x = 0; x < iw; x++) {
                    int X = x + ix;
                    if (X < 0 || X >= sw) continue;
                    int ci = px[(size_t)r * iw + x];
                    uint8_t *o = &img.rgba[((size_t)y * sw + X) * 4];
                    if (ci == transparent || (size_t)ci * 3 + 2 >= pal.size()) {
                        o[3] = 0;
                        continue;
                    }
                    o[0] = pal[(size_t)ci * 3];
                    o[1] = pal[(size_t)ci * 3 + 1];
                    o[2] = pal[(size_t)ci * 3 + 2];
                    o[3] = 255;
                }
            }
            return true;  // first frame only
        } else if (b == 0x3B) {
            break;
        } else {
            return false;
        }
    }
    return false;
}

// ====================================================================== BMP ==
static bool decodeBMP(const uint8_t *d, size_t n, Image &img) {
    if (n < 54 || d[0] != 'B' || d[1] != 'M') return false;
    auto le32 = [&](size_t o) { return (uint32_t)d[o] | ((uint32_t)d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24); };
    uint32_t dataOff = le32(10), hdr = le32(14);
    if (hdr < 40) return false;
    int w = (int)le32(18), h = (int)le32(22), bpp = d[28] | (d[29] << 8);
    uint32_t comp = le32(30), colors = le32(46);
    bool topDown = h < 0;
    if (topDown) h = -h;
    if (w <= 0 || h <= 0 || (long long)w * h > kMaxImagePixels) return false;
    if (comp != 0 && comp != 3) return false;
    std::vector<uint8_t> pal;
    if (bpp <= 8) {
        size_t cnt = colors ? colors : (1u << bpp);
        size_t po = 14 + hdr;
        if (po + cnt * 4 > n) return false;
        for (size_t i = 0; i < cnt; i++) {
            pal.push_back(d[po + i * 4 + 2]);
            pal.push_back(d[po + i * 4 + 1]);
            pal.push_back(d[po + i * 4]);
        }
    }
    uint32_t masks[3] = {0xFF0000, 0x00FF00, 0x0000FF};
    if (comp == 3 && (bpp == 16 || bpp == 32) && hdr >= 40 && 14 + 40 + 12 <= n) {
        for (int i = 0; i < 3; i++) masks[i] = le32(54 + (size_t)i * 4);
    } else if (bpp == 16) {
        masks[0] = 0x7C00;
        masks[1] = 0x03E0;
        masks[2] = 0x001F;
    }
    size_t stride = (((size_t)w * bpp + 31) / 32) * 4;
    if ((size_t)dataOff + stride * (size_t)h > n) return false;
    img.w = w;
    img.h = h;
    img.rgba.assign((size_t)w * h * 4, 255);
    auto chan = [](uint32_t v, uint32_t m) -> uint8_t {
        if (!m) return 255;
        int sh = 0;
        while (!((m >> sh) & 1)) sh++;
        uint32_t mx = m >> sh, c = (v & m) >> sh;
        return (uint8_t)(c * 255 / mx);
    };
    bool anyAlpha = false;
    for (int y = 0; y < h; y++) {
        const uint8_t *src = d + dataOff + stride * (size_t)(topDown ? y : h - 1 - y);
        uint8_t *o = &img.rgba[(size_t)y * w * 4];
        for (int x = 0; x < w; x++, o += 4) {
            if (bpp == 24) {
                o[0] = src[x * 3 + 2];
                o[1] = src[x * 3 + 1];
                o[2] = src[x * 3];
            } else if (bpp == 32) {
                uint32_t v = (uint32_t)src[x * 4] | ((uint32_t)src[x * 4 + 1] << 8) | ((uint32_t)src[x * 4 + 2] << 16) | ((uint32_t)src[x * 4 + 3] << 24);
                o[0] = chan(v, masks[0]);
                o[1] = chan(v, masks[1]);
                o[2] = chan(v, masks[2]);
                if (comp == 3 && hdr >= 56 && le32(66)) {
                    o[3] = chan(v, le32(66));
                    if (o[3]) anyAlpha = true;
                } else if (comp == 0) {
                    o[3] = src[x * 4 + 3];
                    if (o[3]) anyAlpha = true;
                }
            } else if (bpp == 16) {
                uint32_t v = src[x * 2] | (src[x * 2 + 1] << 8);
                o[0] = chan(v, masks[0]);
                o[1] = chan(v, masks[1]);
                o[2] = chan(v, masks[2]);
            } else if (bpp == 8 || bpp == 4 || bpp == 1) {
                int idx;
                if (bpp == 8) idx = src[x];
                else if (bpp == 4) idx = (src[x / 2] >> ((x & 1) ? 0 : 4)) & 15;
                else idx = (src[x / 8] >> (7 - (x & 7))) & 1;
                if ((size_t)idx * 3 + 2 < pal.size()) {
                    o[0] = pal[(size_t)idx * 3];
                    o[1] = pal[(size_t)idx * 3 + 1];
                    o[2] = pal[(size_t)idx * 3 + 2];
                }
            } else {
                return false;
            }
        }
    }
    if (bpp == 32 && !anyAlpha)
        for (size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;  // the 4th byte was padding
    return true;
}

}  // namespace

bool decodeImage(const uint8_t *data, size_t size, Image &out) {
    out = Image();
    if (size < 8) return false;
    bool ok = false;
    if (data[0] == 0x89 && data[1] == 'P') ok = decodePNG(data, size, out);
    else if (data[0] == 0xFF && data[1] == 0xD8) ok = decodeJPEG(data, size, out);
    else if (data[0] == 'G' && data[1] == 'I') ok = decodeGIF(data, size, out);
    else if (data[0] == 'B' && data[1] == 'M') ok = decodeBMP(data, size, out);
    if (!ok) out = Image();
    return ok;
}

}  // namespace gr
