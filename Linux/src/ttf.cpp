#include "ttf.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gr {

// ---------------------------------------------------------------- readers --
// Every read is bounds-checked: a damaged font file must never crash the program.
#define U8(o) ((size_t)(o) < n_ ? d_[(size_t)(o)] : 0u)
static inline uint32_t be16(const uint8_t *d, size_t n, size_t o) {
    return o + 2 <= n ? ((uint32_t)d[o] << 8) | d[o + 1] : 0;
}
static inline uint32_t be32(const uint8_t *d, size_t n, size_t o) {
    return o + 4 <= n ? ((uint32_t)d[o] << 24) | ((uint32_t)d[o + 1] << 16) | ((uint32_t)d[o + 2] << 8) | d[o + 3] : 0;
}
#define U16(o) be16(d_, n_, (o))
#define U32(o) be32(d_, n_, (o))
#define S16(o) ((int)(int16_t)be16(d_, n_, (o)))

bool TTF::findTable(const char *tag, uint32_t &off, uint32_t &len) const {
    uint32_t num = U16(dirOff_ + 4);
    for (uint32_t i = 0; i < num && i < 256; i++) {
        size_t e = dirOff_ + 12 + 16 * (size_t)i;
        if (e + 16 > n_) return false;
        if (std::memcmp(d_ + e, tag, 4) == 0) {
            off = U32(e + 8);
            len = U32(e + 12);
            return (size_t)off <= n_;
        }
    }
    return false;
}

bool TTF::load(const uint8_t *data, size_t size, int faceIndex) {
    d_ = data;
    n_ = size;
    dirOff_ = 0;
    if (size < 12) return false;
    if (std::memcmp(d_, "ttcf", 4) == 0) {  // a collection: take the requested face
        if (faceIndex < 0 || (uint32_t)faceIndex >= U32(8)) return false;
        dirOff_ = U32(12 + 4 * (size_t)faceIndex);
    }
    uint32_t tag = U32(dirOff_);
    if (tag != 0x00010000 && tag != 0x74727565 /*true*/) return false;  // not TrueType outlines

    uint32_t off, len, headOff = 0, hheaOff = 0, maxpOff = 0, os2Off = 0, os2Len = 0, postOff = 0, l;
    if (!findTable("head", headOff, l) || !findTable("hhea", hheaOff, l) || !findTable("maxp", maxpOff, l)) return false;
    if (!findTable("glyf", glyf_, glyfLen_) || !findTable("loca", loca_, l) || !findTable("hmtx", hmtx_, l) ||
        !findTable("cmap", cmap_, l))
        return false;
    upem_ = (int)U16(headOff + 18);
    if (upem_ < 16 || upem_ > 16384) return false;
    locaFmt_ = S16(headOff + 50);
    int macStyle = (int)U16(headOff + 44);
    asc_ = S16(hheaOff + 4);
    desc_ = -S16(hheaOff + 6);
    numHM_ = (int)U16(hheaOff + 34);
    numGlyphs_ = (int)U16(maxpOff + 4);
    if (numHM_ <= 0 || numGlyphs_ <= 0) return false;
    bold_ = (macStyle & 1) != 0;
    weight_ = bold_ ? 700 : 400;
    width_ = 5;
    italic_ = (macStyle & 2) != 0;
    if (findTable("OS/2", os2Off, os2Len) && os2Len >= 64) {
        int sel = (int)U16(os2Off + 62);
        if (sel & 0x20) bold_ = true;
        if (sel & 0x01) italic_ = true;
        int wc = (int)U16(os2Off + 4);
        if (wc >= 100 && wc <= 1000) weight_ = wc;
        int wd = (int)U16(os2Off + 6);
        if (wd >= 1 && wd <= 9) width_ = wd;
        if (wc >= 600 && !(sel & 0x40)) bold_ = bold_ || wc >= 700;
        // some fonts have a tiny hhea ascent; use the typographic one when hhea looks empty
        if (asc_ + desc_ <= 0) {
            asc_ = S16(os2Off + 68);
            desc_ = -S16(os2Off + 70);
        }
    }
    if (asc_ + desc_ <= 0) {
        asc_ = upem_ * 4 / 5;
        desc_ = upem_ / 5;
    }
    if (desc_ < 0) desc_ = 0;
    mono_ = false;
    if (findTable("post", postOff, l)) mono_ = U32(postOff + 12) != 0;
    if (!findTable("name", name_, nameLen_)) name_ = nameLen_ = 0;

    // pick a Unicode cmap
    uint32_t nsub = U16(cmap_ + 2);
    int best = 0;
    for (uint32_t i = 0; i < nsub && i < 64; i++) {
        uint32_t plat = U16(cmap_ + 4 + 8 * i), enc = U16(cmap_ + 6 + 8 * i), so = U32(cmap_ + 8 + 8 * i);
        uint32_t fmt = U16(cmap_ + so);
        int score = 0;
        if (plat == 3 && enc == 10 && fmt == 12) score = 4;
        else if (plat == 0 && fmt == 12) score = 3;
        else if (plat == 3 && enc == 1 && fmt == 4) score = 2;
        else if (plat == 0 && fmt == 4) score = 1;
        if (score > best) {
            best = score;
            cmapSub_ = cmap_ + so;
            cmapFmt_ = (int)fmt;
        }
    }
    (void)off;
    (void)len;
    return best > 0;
}

int TTF::glyphIndex(uint32_t cp) const {
    if (cmapFmt_ == 4) {
        if (cp > 0xFFFF) return 0;
        uint32_t segX2 = U16(cmapSub_ + 6);
        uint32_t endO = cmapSub_ + 14, startO = endO + segX2 + 2, deltaO = startO + segX2, rangeO = deltaO + segX2;
        uint32_t lo = 0, hi = segX2 / 2;
        while (lo < hi) {  // first segment whose endCode >= cp
            uint32_t mid = (lo + hi) / 2;
            if (U16(endO + 2 * mid) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= segX2 / 2) return 0;
        uint32_t start = U16(startO + 2 * lo);
        if (cp < start) return 0;
        uint32_t delta = U16(deltaO + 2 * lo), ro = U16(rangeO + 2 * lo);
        if (ro == 0) return (int)((cp + delta) & 0xFFFF);
        uint32_t g = U16(rangeO + 2 * lo + ro + 2 * (cp - start));
        return g ? (int)((g + delta) & 0xFFFF) : 0;
    }
    if (cmapFmt_ == 12) {
        uint32_t ng = U32(cmapSub_ + 12), lo = 0, hi = ng;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2, g = cmapSub_ + 16 + 12 * mid;
            if (U32(g + 4) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= ng) return 0;
        uint32_t g = cmapSub_ + 16 + 12 * lo;
        if (cp < U32(g)) return 0;
        return (int)(U32(g + 8) + (cp - U32(g)));
    }
    return 0;
}

int TTF::advanceUnits(int gid) const {
    if (gid < 0) gid = 0;
    int i = gid < numHM_ ? gid : numHM_ - 1;
    return (int)U16(hmtx_ + 4 * (size_t)i);
}

// ------------------------------------------------------------------ names --
std::string TTF::nameString(int id) const {
    if (!name_) return "";
    uint32_t count = U16(name_ + 2), strOff = name_ + U16(name_ + 4);
    std::string best;
    int bestScore = -1;
    for (uint32_t i = 0; i < count && i < 512; i++) {
        size_t r = name_ + 6 + 12 * (size_t)i;
        if ((int)U16(r + 6) != id) continue;
        uint32_t plat = U16(r), enc = U16(r + 2), len = U16(r + 8), off = U16(r + 10);
        std::string s;
        int score = -1;
        if (plat == 3 || plat == 0) {  // UTF-16BE
            for (uint32_t k = 0; k + 1 < len; k += 2) {
                uint32_t cp = U16(strOff + off + k);
                if (cp >= 0xD800 && cp < 0xDC00 && k + 3 < len) {
                    uint32_t lo = U16(strOff + off + k + 2);
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    k += 2;
                }
                if (cp < 0x80) s.push_back((char)cp);
                else if (cp < 0x800) {
                    s.push_back((char)(0xC0 | (cp >> 6)));
                    s.push_back((char)(0x80 | (cp & 63)));
                } else if (cp < 0x10000) {
                    s.push_back((char)(0xE0 | (cp >> 12)));
                    s.push_back((char)(0x80 | ((cp >> 6) & 63)));
                    s.push_back((char)(0x80 | (cp & 63)));
                } else {
                    s.push_back((char)(0xF0 | (cp >> 18)));
                    s.push_back((char)(0x80 | ((cp >> 12) & 63)));
                    s.push_back((char)(0x80 | ((cp >> 6) & 63)));
                    s.push_back((char)(0x80 | (cp & 63)));
                }
            }
            score = (plat == 3 && (enc == 1 || enc == 10)) ? 3 : 2;
        } else if (plat == 1 && enc == 0) {  // Mac Roman: only ASCII is kept
            for (uint32_t k = 0; k < len; k++) {
                uint32_t c = U8(strOff + off + k);
                if (c < 0x80) s.push_back((char)c);
            }
            score = 1;
        }
        if (score > bestScore && !s.empty()) {
            bestScore = score;
            best = s;
        }
    }
    return best;
}

std::string TTF::family() const {
    std::string s = nameString(16);
    return s.empty() ? nameString(1) : s;
}
std::string TTF::subfamily() const {
    std::string s = nameString(17);
    return s.empty() ? nameString(2) : s;
}

// --------------------------------------------------------------- outlines --
bool TTF::outline(int gid, Contours &out, int depth) const {
    if (gid < 0 || gid >= numGlyphs_ || depth > 6) return false;
    uint32_t o0, o1;
    if (locaFmt_ == 0) {
        o0 = U16(loca_ + 2 * (size_t)gid) * 2;
        o1 = U16(loca_ + 2 * (size_t)gid + 2) * 2;
    } else {
        o0 = U32(loca_ + 4 * (size_t)gid);
        o1 = U32(loca_ + 4 * (size_t)gid + 4);
    }
    if (o1 <= o0) return true;  // empty glyph (space)
    if (o1 > glyfLen_ || (size_t)glyf_ + o1 > n_) return false;
    size_t g = glyf_ + o0, gend = glyf_ + o1;
    int nc = S16(g);
    size_t p = g + 10;
    if (nc >= 0) {
        std::vector<int> ends((size_t)nc);
        for (int i = 0; i < nc; i++) ends[(size_t)i] = (int)U16(p + 2 * (size_t)i);
        p += 2 * (size_t)nc;
        int npts = nc ? ends[(size_t)nc - 1] + 1 : 0;
        if (npts <= 0 || npts > 20000) return true;
        for (int i = 1; i < nc; i++)
            if (ends[(size_t)i] < ends[(size_t)i - 1]) return false;
        p += 2 + U16(p);  // instructions
        std::vector<uint8_t> flags((size_t)npts);
        for (int i = 0; i < npts;) {
            if (p >= gend) return false;
            uint8_t f = d_[p++];
            flags[(size_t)i++] = f;
            if (f & 8) {
                if (p >= gend) return false;
                int rep = d_[p++];
                while (rep-- > 0 && i < npts) flags[(size_t)i++] = f;
            }
        }
        std::vector<int> xs((size_t)npts), ys((size_t)npts);
        int v = 0;
        for (int i = 0; i < npts; i++) {
            uint8_t f = flags[(size_t)i];
            if (f & 2) {
                if (p >= gend) return false;
                int dx = d_[p++];
                v += (f & 16) ? dx : -dx;
            } else if (!(f & 16)) {
                if (p + 2 > gend) return false;
                v += S16(p);
                p += 2;
            }
            xs[(size_t)i] = v;
        }
        v = 0;
        for (int i = 0; i < npts; i++) {
            uint8_t f = flags[(size_t)i];
            if (f & 4) {
                if (p >= gend) return false;
                int dy = d_[p++];
                v += (f & 32) ? dy : -dy;
            } else if (!(f & 32)) {
                if (p + 2 > gend) return false;
                v += S16(p);
                p += 2;
            }
            ys[(size_t)i] = v;
        }
        int start = 0;
        for (int c = 0; c < nc; c++) {
            std::vector<Pt> ct;
            for (int i = start; i <= ends[(size_t)c]; i++) ct.push_back(Pt{(float)xs[(size_t)i], (float)ys[(size_t)i], (flags[(size_t)i] & 1) != 0});
            start = ends[(size_t)c] + 1;
            if (ct.size() >= 2) out.push_back(ct);
        }
        return true;
    }
    // composite glyph
    for (int guard = 0; guard < 64; guard++) {
        if (p + 4 > gend) return false;
        uint32_t fl = U16(p), sub = U16(p + 2);
        p += 4;
        int a1, a2;
        if (fl & 1) {
            a1 = S16(p);
            a2 = S16(p + 2);
            p += 4;
        } else {
            a1 = (int8_t)U8(p);
            a2 = (int8_t)U8(p + 1);
            p += 2;
        }
        float m[4] = {1, 0, 0, 1};
        if (fl & 8) {
            m[0] = m[3] = (float)S16(p) / 16384.f;
            p += 2;
        } else if (fl & 0x40) {
            m[0] = (float)S16(p) / 16384.f;
            m[3] = (float)S16(p + 2) / 16384.f;
            p += 4;
        } else if (fl & 0x80) {
            m[0] = (float)S16(p) / 16384.f;
            m[1] = (float)S16(p + 2) / 16384.f;
            m[2] = (float)S16(p + 4) / 16384.f;
            m[3] = (float)S16(p + 6) / 16384.f;
            p += 8;
        }
        Contours sc;
        if (!outline((int)sub, sc, depth + 1)) return false;
        float dx = 0, dy = 0;
        if (fl & 2) {  // arguments are x/y offsets (point matching is not supported)
            dx = (float)a1;
            dy = (float)a2;
        }
        for (size_t i = 0; i < sc.size(); i++) {
            for (size_t k = 0; k < sc[i].size(); k++) {
                Pt &q = sc[i][k];
                float x = q.x * m[0] + q.y * m[2] + dx, y = q.x * m[1] + q.y * m[3] + dy;
                q.x = x;
                q.y = y;
            }
            out.push_back(sc[i]);
        }
        if (!(fl & 0x20)) break;
    }
    return true;
}

// ------------------------------------------------------------ rasterizing --
namespace {
struct Acc {
    int w, h;
    std::vector<float> a;
    void line(float x0, float y0, float x1, float y1) {
        if (y0 == y1) return;
        float dir = 1.f;
        if (y0 > y1) {
            std::swap(x0, x1);
            std::swap(y0, y1);
            dir = -1.f;
        }
        float dxdy = (x1 - x0) / (y1 - y0);
        float x = x0;
        if (y0 < 0) x -= y0 * dxdy;
        int ys = std::max(0, (int)std::floor(y0)), ye = std::min(h, (int)std::ceil(y1));
        for (int y = ys; y < ye; y++) {
            float dy = std::min((float)(y + 1), y1) - std::max((float)y, y0);
            float xnext = x + dxdy * dy;
            float d = dy * dir;
            float xa = x < xnext ? x : xnext, xb = x < xnext ? xnext : x;
            float x0f = std::floor(xa);
            int x0i = (int)x0f;
            float x1c = std::ceil(xb);
            int x1i = (int)x1c;
            float *row = &a[(size_t)y * (size_t)(w + 2)];
            if (x1i <= x0i + 1) {
                float xmf = 0.5f * (x + xnext) - x0f;
                row[x0i] += d - d * xmf;
                row[x0i + 1] += d * xmf;
            } else {
                float s = 1.f / (xb - xa);
                float xf0 = xa - x0f;
                float a0 = 0.5f * s * (1.f - xf0) * (1.f - xf0);
                float xf1 = xb - x1c + 1.f;
                float am = 0.5f * s * xf1 * xf1;
                row[x0i] += d * a0;
                if (x1i == x0i + 2) {
                    row[x0i + 1] += d * (1.f - a0 - am);
                } else {
                    float a1 = s * (1.5f - xf0);
                    row[x0i + 1] += d * (a1 - a0);
                    for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += d * s;
                    float a2 = a1 + (float)(x1i - x0i - 3) * s;
                    row[x1i - 1] += d * (1.f - a2 - am);
                }
                row[x1i] += d * am;
            }
            x = xnext;
        }
    }
};
}  // namespace

bool TTF::rasterize(int gid, double px, double shear, GlyphBitmap &out) const {
    out = GlyphBitmap();
    Contours cs;
    if (!outline(gid, cs, 0)) return false;
    if (cs.empty()) return true;
    const float sc = (float)(px / upem_), sh = (float)shear;
    // device-space points (y down)
    std::vector<std::vector<Pt> > pts(cs.size());
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (size_t i = 0; i < cs.size(); i++) {
        for (size_t k = 0; k < cs[i].size(); k++) {
            Pt q = cs[i][k];
            Pt r = {(q.x + sh * q.y) * sc, -q.y * sc, q.on};
            pts[i].push_back(r);
            minx = std::min(minx, r.x);
            maxx = std::max(maxx, r.x);
            miny = std::min(miny, r.y);
            maxy = std::max(maxy, r.y);
        }
    }
    int ox = (int)std::floor(minx) - 1, oy = (int)std::floor(miny) - 1;
    int w = (int)std::ceil(maxx) - ox + 1, h = (int)std::ceil(maxy) - oy + 1;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
    Acc acc;
    acc.w = w;
    acc.h = h;
    acc.a.assign((size_t)(w + 2) * (size_t)h, 0.f);
    for (size_t i = 0; i < pts.size(); i++) {
        std::vector<Pt> &c = pts[i];
        size_t n = c.size();
        // find a starting on-curve point
        Pt start;
        size_t first;
        if (c[0].on) {
            start = c[0];
            first = 1;
        } else if (c[n - 1].on) {
            start = c[n - 1];
            first = 0;
            n--;
        } else {
            start = Pt{(c[0].x + c[n - 1].x) / 2, (c[0].y + c[n - 1].y) / 2, true};
            first = 0;
        }
        float cx = start.x - ox, cy = start.y - oy;
        const float sx = cx, sy = cy;
        Pt ctrl = {0, 0, false};
        bool haveCtrl = false;
        auto lineTo = [&](float x, float y) {
            acc.line(cx, cy, x, y);
            cx = x;
            cy = y;
        };
        auto quadTo = [&](float qx, float qy, float x, float y) {
            float len = std::fabs(qx - cx) + std::fabs(qy - cy) + std::fabs(x - qx) + std::fabs(y - qy);
            int steps = std::max(2, std::min(24, (int)std::ceil(std::sqrt(len) * 1.2)));
            float px0 = cx, py0 = cy;
            for (int s = 1; s <= steps; s++) {
                float t = (float)s / (float)steps, u = 1 - t;
                float nx = u * u * px0 + 2 * u * t * qx + t * t * x, ny = u * u * py0 + 2 * u * t * qy + t * t * y;
                acc.line(cx, cy, nx, ny);
                cx = nx;
                cy = ny;
            }
        };
        for (size_t k = first; k < n; k++) {
            float x = c[k].x - ox, y = c[k].y - oy;
            if (c[k].on) {
                if (haveCtrl) {
                    quadTo(ctrl.x, ctrl.y, x, y);
                    haveCtrl = false;
                } else {
                    lineTo(x, y);
                }
            } else {
                if (haveCtrl) {
                    float mx = (ctrl.x + x) / 2, my = (ctrl.y + y) / 2;
                    quadTo(ctrl.x, ctrl.y, mx, my);
                }
                ctrl = Pt{x, y, false};
                haveCtrl = true;
            }
        }
        if (haveCtrl) quadTo(ctrl.x, ctrl.y, sx, sy);
        else lineTo(sx, sy);
    }
    out.w = w;
    out.h = h;
    out.left = ox;
    out.top = -oy;
    out.a.resize((size_t)w * (size_t)h);
    for (int y = 0; y < h; y++) {
        float run = 0;
        const float *row = &acc.a[(size_t)y * (size_t)(w + 2)];
        for (int x = 0; x < w; x++) {
            run += row[x];
            float v = std::fabs(run);
            if (v > 1.f) v = 1.f;
            out.a[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)(v * 255.f + 0.5f);
        }
    }
    return true;
}

}  // namespace gr
