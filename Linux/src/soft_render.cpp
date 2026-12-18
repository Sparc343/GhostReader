#include "soft_render.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mdr {

void Canvas::resize(int W, int H) {
    w = std::max(0, W);
    h = std::max(0, H);
    px.assign((size_t)w * (size_t)h, 0);
    resetClip();
}

void Canvas::setClip(int x0, int y0, int x1, int y1) {
    cx0 = std::max(0, x0);
    cy0 = std::max(0, y0);
    cx1 = std::min(w, x1);
    cy1 = std::min(h, y1);
}

static inline unsigned mix8(unsigned dst, unsigned src, unsigned a) {
    unsigned v = src * a + dst * (255 - a) + 128;
    return (v + (v >> 8)) >> 8;
}

static inline uint32_t blendPx(uint32_t dst, Color src, unsigned a) {
    if (a >= 255) return src & 0xFFFFFF;
    if (a == 0) return dst;
    unsigned r = mix8((dst >> 16) & 255, (src >> 16) & 255, a);
    unsigned g = mix8((dst >> 8) & 255, (src >> 8) & 255, a);
    unsigned b = mix8(dst & 255, src & 255, a);
    return (r << 16) | (g << 8) | b;
}

Color mixColor(Color a, Color b, int t) {
    return blendPx(a, b, (unsigned)std::max(0, std::min(255, t)));
}

void fillRect(Canvas &c, int x, int y, int w, int h, Color col) {
    int x0 = std::max(x, c.cx0), y0 = std::max(y, c.cy0), x1 = std::min(x + w, c.cx1), y1 = std::min(y + h, c.cy1);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t v = col & 0xFFFFFF;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *p = c.row(yy);
        for (int xx = x0; xx < x1; xx++) p[xx] = v;
    }
}

void blendRect(Canvas &c, int x, int y, int w, int h, Color col, int alpha) {
    int x0 = std::max(x, c.cx0), y0 = std::max(y, c.cy0), x1 = std::min(x + w, c.cx1), y1 = std::min(y + h, c.cy1);
    if (x0 >= x1 || y0 >= y1 || alpha <= 0) return;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *p = c.row(yy);
        for (int xx = x0; xx < x1; xx++) p[xx] = blendPx(p[xx], col, (unsigned)alpha);
    }
}

void hline(Canvas &c, int x0, int x1, int y, Color col) { fillRect(c, x0, y, x1 - x0, 1, col); }
void vline(Canvas &c, int x, int y0, int y1, Color col) { fillRect(c, x, y0, 1, y1 - y0, col); }
void frameRect(Canvas &c, int x, int y, int w, int h, Color col) {
    if (w <= 0 || h <= 0) return;
    hline(c, x, x + w, y, col);
    hline(c, x, x + w, y + h - 1, col);
    vline(c, x, y, y + h, col);
    vline(c, x + w - 1, y, y + h, col);
}

// ------------------------------------------------- anti-aliased shapes ------
static inline double sdRoundRect(double px, double py, double cx, double cy, double hw, double hh, double r) {
    double qx = std::fabs(px - cx) - hw + r, qy = std::fabs(py - cy) - hh + r;
    double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0) - r;
}

template <class Cov>
static void shape(Canvas &c, double bx0, double by0, double bx1, double by1, Color col, Cov cov) {
    int x0 = std::max((int)std::floor(bx0) - 1, c.cx0), y0 = std::max((int)std::floor(by0) - 1, c.cy0);
    int x1 = std::min((int)std::ceil(bx1) + 1, c.cx1), y1 = std::min((int)std::ceil(by1) + 1, c.cy1);
    for (int y = y0; y < y1; y++) {
        uint32_t *p = c.row(y);
        for (int x = x0; x < x1; x++) {
            double a = cov(x + 0.5, y + 0.5);
            if (a <= 0) continue;
            p[x] = blendPx(p[x], col, (unsigned)(std::min(1.0, a) * 255 + 0.5));
        }
    }
}

void fillRoundRect(Canvas &c, double x0, double y0, double x1, double y1, double r, Color col) {
    r = std::min(r, std::min((x1 - x0) / 2, (y1 - y0) / 2));
    double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
    shape(c, x0, y0, x1, y1, col, [&](double px, double py) { return 0.5 - sdRoundRect(px, py, cx, cy, hw, hh, r); });
}

void strokeRoundRect(Canvas &c, double x0, double y0, double x1, double y1, double r, double lw, Color col) {
    r = std::min(r, std::min((x1 - x0) / 2, (y1 - y0) / 2));
    double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
    shape(c, x0 - lw, y0 - lw, x1 + lw, y1 + lw, col, [&](double px, double py) {
        return lw / 2 + 0.5 - std::fabs(sdRoundRect(px, py, cx, cy, hw, hh, r));
    });
}

static inline double sdEllipse(double px, double py, double cx, double cy, double rx, double ry) {
    double dx = (px - cx) / rx, dy = (py - cy) / ry;
    return (std::sqrt(dx * dx + dy * dy) - 1.0) * std::min(rx, ry);
}

void fillEllipse(Canvas &c, double cx, double cy, double rx, double ry, Color col) {
    shape(c, cx - rx, cy - ry, cx + rx, cy + ry, col, [&](double px, double py) { return 0.5 - sdEllipse(px, py, cx, cy, rx, ry); });
}

void strokeEllipse(Canvas &c, double cx, double cy, double rx, double ry, Color col) {
    shape(c, cx - rx, cy - ry, cx + rx, cy + ry, col,
          [&](double px, double py) { return 1.0 - std::fabs(sdEllipse(px, py, cx, cy, rx - 0.5, ry - 0.5)); });
}

// -------------------------------------------------------------------- text --
int drawText(Canvas &c, SoftMeasurer &m, const FontSpec &f, const wchar_t *s, int n, int x, int baseline, Color col) {
    int pen = x;
    for (int i = 0; i < n; i++) {
        const GlyphRef &r = m.ref(f, (uint32_t)s[i]);
        const gr::GlyphBitmap *bm = m.bitmap(r, f.px);
        if (bm && bm->w > 0 && bm->h > 0) {
            for (int pass = 0; pass < (r.synthBold ? 2 : 1); pass++) {
                int gx = pen + bm->left + pass, gy = baseline - bm->top;
                if (gx >= c.cx1 || gy >= c.cy1 || gx + bm->w <= c.cx0 || gy + bm->h <= c.cy0) continue;
                int sx0 = std::max(0, c.cx0 - gx), sx1 = std::min(bm->w, c.cx1 - gx);
                int sy0 = std::max(0, c.cy0 - gy), sy1 = std::min(bm->h, c.cy1 - gy);
                for (int sy = sy0; sy < sy1; sy++) {
                    uint32_t *dst = c.row(gy + sy) + gx;
                    const uint8_t *src = &bm->a[(size_t)sy * (size_t)bm->w];
                    for (int sx = sx0; sx < sx1; sx++) {
                        unsigned a = src[sx];
                        if (a) dst[sx] = blendPx(dst[sx], col, a);
                    }
                }
            }
        }
        pen += r.adv;
    }
    return pen - x;
}

// ---------------------------------------------------------------- pictures --
void blitRGBA(Canvas &c, int x, int y, int w, int h, const uint8_t *rgba) {
    int x0 = std::max(x, c.cx0), y0 = std::max(y, c.cy0), x1 = std::min(x + w, c.cx1), y1 = std::min(y + h, c.cy1);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *dst = c.row(yy);
        const uint8_t *src = rgba + ((size_t)(yy - y) * (size_t)w + (size_t)(x0 - x)) * 4;
        for (int xx = x0; xx < x1; xx++, src += 4) {
            unsigned a = src[3];
            if (a == 0) continue;
            dst[xx] = blendPx(dst[xx], ((Color)src[0] << 16) | ((Color)src[1] << 8) | src[2], a);
        }
    }
}

namespace {
struct Tap {
    int start, count;
    size_t w;  // offset into the weights array
};
static void makeTaps(int srcN, int dstN, std::vector<Tap> &taps, std::vector<float> &wts) {
    taps.resize((size_t)dstN);
    double scale = (double)srcN / dstN;
    for (int i = 0; i < dstN; i++) {
        Tap &t = taps[(size_t)i];
        t.w = wts.size();
        if (scale <= 1.0) {  // enlarging: bilinear
            double c = (i + 0.5) * scale - 0.5;
            int a = (int)std::floor(c);
            double f = c - a;
            int a0 = std::max(0, std::min(srcN - 1, a)), a1 = std::max(0, std::min(srcN - 1, a + 1));
            if (a0 == a1) {
                t.start = a0;
                t.count = 1;
                wts.push_back(1.f);
            } else {
                t.start = a0;
                t.count = 2;
                wts.push_back((float)(1 - f));
                wts.push_back((float)f);
            }
        } else {  // shrinking: average over the covered source span
            double s0 = i * scale, s1 = (i + 1) * scale;
            int a = (int)std::floor(s0), b = std::min(srcN, (int)std::ceil(s1));
            t.start = a;
            t.count = std::max(1, b - a);
            double sum = 0;
            std::vector<float> tmp;
            for (int k = a; k < a + t.count; k++) {
                double lo = std::max(s0, (double)k), hi = std::min(s1, (double)(k + 1));
                double wv = std::max(0.0, hi - lo);
                tmp.push_back((float)wv);
                sum += wv;
            }
            for (size_t k = 0; k < tmp.size(); k++) wts.push_back((float)(tmp[k] / (sum > 0 ? sum : 1)));
        }
    }
}
}  // namespace

void scaleRGBA(const gr::Image &src, int w, int h, std::vector<uint8_t> &out) {
    out.assign((size_t)w * (size_t)h * 4, 0);
    if (w <= 0 || h <= 0 || src.w <= 0 || src.h <= 0) return;
    std::vector<Tap> tx, ty;
    std::vector<float> wx, wy;
    makeTaps(src.w, w, tx, wx);
    makeTaps(src.h, h, ty, wy);
    // horizontal pass into premultiplied floats (w x src.h)
    std::vector<float> tmp((size_t)w * (size_t)src.h * 4);
    for (int y = 0; y < src.h; y++) {
        const uint8_t *row = &src.rgba[(size_t)y * (size_t)src.w * 4];
        float *o = &tmp[(size_t)y * (size_t)w * 4];
        for (int x = 0; x < w; x++, o += 4) {
            const Tap &t = tx[(size_t)x];
            float r = 0, g = 0, b = 0, a = 0;
            for (int k = 0; k < t.count; k++) {
                const uint8_t *p = row + (size_t)(t.start + k) * 4;
                float wt = wx[t.w + (size_t)k], pa = p[3] * wt;
                r += p[0] * pa;
                g += p[1] * pa;
                b += p[2] * pa;
                a += pa;
            }
            o[0] = r;
            o[1] = g;
            o[2] = b;
            o[3] = a;
        }
    }
    for (int y = 0; y < h; y++) {
        const Tap &t = ty[(size_t)y];
        uint8_t *o = &out[(size_t)y * (size_t)w * 4];
        for (int x = 0; x < w; x++, o += 4) {
            float r = 0, g = 0, b = 0, a = 0;
            for (int k = 0; k < t.count; k++) {
                const float *p = &tmp[((size_t)(t.start + k) * (size_t)w + (size_t)x) * 4];
                float wt = wy[t.w + (size_t)k];
                r += p[0] * wt;
                g += p[1] * wt;
                b += p[2] * wt;
                a += p[3] * wt;
            }
            if (a > 0.0001f) {
                o[0] = (uint8_t)std::min(255.f, r / a + 0.5f);
                o[1] = (uint8_t)std::min(255.f, g / a + 0.5f);
                o[2] = (uint8_t)std::min(255.f, b / a + 0.5f);
                o[3] = (uint8_t)std::min(255.f, a + 0.5f);
            }
        }
    }
}

// ------------------------------------------------------------------ page ---
static void drawCheck(Canvas &c, int x, int y, int s, Color col, bool checked) {
    frameRect(c, x, y, s, s, col);
    if (checked) {
        // two parallel 1px polylines, no anti-aliasing (crisp like the Windows version)
        for (int k = 0; k < 2; k++) {
            int ax = x + s / 5, ay = y + s / 2 + k, bx = x + s * 2 / 5, by = y + s * 7 / 10 + k, cx = x + s * 4 / 5, cy = y + s / 4 + k;
            auto line = [&](int x0, int y0, int x1, int y1) {
                int dx = std::abs(x1 - x0), dy = std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx - dy;
                for (;;) {
                    fillRect(c, x0, y0, 1, 1, col);
                    if (x0 == x1 && y0 == y1) break;
                    int e2 = 2 * err;
                    if (e2 > -dy) {
                        err -= dy;
                        x0 += sx;
                    }
                    if (e2 < dx) {
                        err += dx;
                        y0 += sy;
                    }
                }
            };
            line(ax, ay, bx, by);
            line(bx, by, cx, cy);
        }
    }
}

static void drawTextItem(Canvas &c, SoftMeasurer &m, const Item &it, int x, int y) {
    int w = drawText(c, m, it.font, it.text.c_str(), (int)it.text.size(), x, y + it.asc, it.color);
    if (it.font.flags & (F_UNDERLINE | F_STRIKE)) {
        FontMetrics fm = m.metrics(it.font);
        int thick = std::max(1, it.font.px / 16);
        int base = y + it.asc;
        if (it.font.flags & F_UNDERLINE) fillRect(c, x, base + std::max(1, fm.descent / 3), w, thick, it.color);
        if (it.font.flags & F_STRIKE) fillRect(c, x, base - std::max(2, fm.ascent * 3 / 10), w, thick, it.color);
    }
}

void paintPage(Canvas &c, int W, int H, const PaintState &st, const ImageDrawFn &drawImage) {
    const Layout &L = *st.layout;
    SoftMeasurer &m = *st.meas;
    const Theme &th = *st.theme;
    fillRect(c, 0, 0, W, H, th.background);

    const int top = st.scrollY, bottom = st.scrollY + H;
    const int left = st.scrollX, right = st.scrollX + W;

    if (st.findOpen && st.matches && !st.matches->empty()) {
        for (size_t i = 0; i < st.matches->size(); i++) {
            const Match &mt = (*st.matches)[i];
            const Item &it = L.items[mt.item];
            if (it.y + it.h < top || it.y > bottom) continue;
            int x1 = mt.off == 0 ? 0 : m.textWidth(it.font, it.text.c_str(), mt.off);
            int x2 = m.textWidth(it.font, it.text.c_str(), mt.off + mt.len);
            Color col = ((int)i == st.curMatch) ? (st.dark ? 0x9a6b1f : 0xffc94d) : (st.dark ? 0x5c4b1e : 0xfff3a8);
            fillRect(c, it.x + x1 - left, it.y - top, x2 - x1, it.h, col);
        }
    }
    if (st.hasSel) {
        std::vector<Rect> rects;
        selectionRects(L, m, st.selA, st.selB, rects);
        for (size_t i = 0; i < rects.size(); i++) {
            const Rect &r = rects[i];
            if (r.y + r.h < top || r.y > bottom) continue;
            fillRect(c, r.x - left, r.y - top, r.w, r.h, th.selection);
        }
    }

    for (size_t i = 0; i < L.items.size(); i++) {
        const Item &it = L.items[i];
        if (it.y + it.h < top || it.y > bottom || it.x + it.w < left || it.x > right) continue;
        int x = it.x - left, y = it.y - top;
        switch (it.kind) {
            case IK_TEXT:
                drawTextItem(c, m, it, x, y);
                break;
            case IK_FILL:
                fillRect(c, x, y, it.w, it.h, it.color);
                break;
            case IK_ROUND_FRAME:
                strokeRoundRect(c, x + 0.5, y + 0.5, x + it.w - 0.5, y + it.h - 0.5, 3.0, 1.0, it.color);
                break;
            case IK_ELLIPSE_FILL:
                fillEllipse(c, x + (it.w + 1) / 2.0, y + (it.h + 1) / 2.0, (it.w + 1) / 2.0, (it.h + 1) / 2.0, it.color);
                break;
            case IK_ELLIPSE_FRAME:
                strokeEllipse(c, x + (it.w + 1) / 2.0, y + (it.h + 1) / 2.0, (it.w + 1) / 2.0, (it.h + 1) / 2.0, it.color);
                break;
            case IK_CHECK:
                drawCheck(c, x, y, it.w, it.color, it.aux != 0);
                break;
            case IK_IMAGE:
                if (drawImage && it.aux >= 0 && it.aux < (int)L.images.size()) drawImage(c, L.images[it.aux], x, y, it.w, it.h);
                break;
        }
    }
}

}  // namespace mdr
