#include "cairo_render.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mdr {

static std::string utf8Of(unsigned cp) {
    std::string s;
    if (cp < 0x80) {
        s.push_back((char)cp);
    } else if (cp < 0x800) {
        s.push_back((char)(0xC0 | (cp >> 6)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back((char)(0xE0 | (cp >> 12)));
        s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        s.push_back((char)(0xF0 | (cp >> 18)));
        s.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    }
    return s;
}

// -------------------------------------------------------------- measurer ---

CairoMeasurer::CairoMeasurer() {
    opts = cairo_font_options_create();
    // Whole-pixel glyph advances, like GDI: the layout engine then agrees exactly
    // with what is drawn.  Gray anti-aliasing keeps the result predictable.
    cairo_font_options_set_hint_metrics(opts, CAIRO_HINT_METRICS_ON);
    cairo_font_options_set_hint_style(opts, CAIRO_HINT_STYLE_SLIGHT);
    cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_GRAY);
}

CairoMeasurer::~CairoMeasurer() {
    clear();
    cairo_font_options_destroy(opts);
}

void CairoMeasurer::clear() {
    for (std::map<FontSpec, FontData>::iterator it = fonts.begin(); it != fonts.end(); ++it)
        if (it->second.sf) cairo_scaled_font_destroy(it->second.sf);
    fonts.clear();
}

void CairoMeasurer::setFaces(const std::string &body, const std::string &mono) {
    bodyFace = body;
    monoFace = mono;
    clear();
}

CairoMeasurer::FontData &CairoMeasurer::data(const FontSpec &f) {
    std::map<FontSpec, FontData>::iterator it = fonts.find(f);
    if (it != fonts.end()) return it->second;
    FontData &d = fonts[f];
    const std::string &face = (f.flags & F_MONO) ? monoFace : bodyFace;
    cairo_font_face_t *ff = cairo_toy_font_face_create(
        face.c_str(), (f.flags & F_ITALIC) ? CAIRO_FONT_SLANT_ITALIC : CAIRO_FONT_SLANT_NORMAL,
        (f.flags & F_BOLD) ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_matrix_t fm, ctm;
    cairo_matrix_init_scale(&fm, f.px, f.px);
    cairo_matrix_init_identity(&ctm);
    d.sf = cairo_scaled_font_create(ff, &fm, &ctm, opts);
    cairo_font_face_destroy(ff);
    cairo_font_extents_t fe;
    cairo_scaled_font_extents(d.sf, &fe);
    d.met.ascent = (int)std::lround(fe.ascent);
    d.met.descent = (int)std::lround(fe.descent);
    for (int i = 0; i < 128; i++) d.ascii[i] = -1;
    return d;
}

cairo_scaled_font_t *CairoMeasurer::font(const FontSpec &f) { return data(f).sf; }

int CairoMeasurer::advance(FontData &d, unsigned cp) {
    if (cp < 128 && d.ascii[cp] >= 0) return d.ascii[cp];
    if (cp >= 128) {
        std::unordered_map<unsigned, int>::iterator it = d.other.find(cp);
        if (it != d.other.end()) return it->second;
    }
    std::string u = utf8Of(cp);
    cairo_text_extents_t te;
    cairo_scaled_font_text_extents(d.sf, u.c_str(), &te);
    int a = (int)std::lround(te.x_advance);
    if (cp < 128) d.ascii[cp] = a;
    else d.other[cp] = a;
    return a;
}

int CairoMeasurer::textWidth(const FontSpec &f, const wchar_t *s, int n) {
    if (n <= 0) return 0;
    FontData &d = data(f);
    int w = 0;
    for (int i = 0; i < n; i++) w += advance(d, (unsigned)s[i]);
    return w;
}

FontMetrics CairoMeasurer::metrics(const FontSpec &f) { return data(f).met; }

// --------------------------------------------------------------- painting --

void setColor(cairo_t *cr, Color c) {
    cairo_set_source_rgb(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
}

void fillRect(cairo_t *cr, int x, int y, int w, int h, Color c) {
    if (w <= 0 || h <= 0) return;
    setColor(cr, c);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

static void roundPath(cairo_t *cr, double x0, double y0, double x1, double y1, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x1 - r, y0 + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x1 - r, y1 - r, r, 0, M_PI / 2);
    cairo_arc(cr, x0 + r, y1 - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x0 + r, y0 + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

void fillRoundRect(cairo_t *cr, double x0, double y0, double x1, double y1, double r, Color c) {
    r = std::min(r, std::min((x1 - x0) / 2, (y1 - y0) / 2));
    roundPath(cr, x0, y0, x1, y1, r);
    setColor(cr, c);
    cairo_fill(cr);
}

static void drawCheck(cairo_t *cr, int x, int y, int s, Color c, bool checked) {
    setColor(cr, c);
    cairo_set_line_width(cr, 1.0);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_rectangle(cr, x + 0.5, y + 0.5, s - 1, s - 1);
    cairo_stroke(cr);
    if (checked) {
        for (int k = 0; k < 2; k++) {
            cairo_move_to(cr, x + s / 5 + 0.5, y + s / 2 + k + 0.5);
            cairo_line_to(cr, x + s * 2 / 5 + 0.5, y + s * 7 / 10 + k + 0.5);
            cairo_line_to(cr, x + s * 4 / 5 + 0.5, y + s / 4 + k + 0.5);
            cairo_stroke(cr);
        }
    }
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
}

static void drawText(cairo_t *cr, CairoMeasurer &m, const Item &it, int x, int y) {
    std::string u = wideToUtf8(it.text);
    setColor(cr, it.color);
    cairo_set_scaled_font(cr, m.font(it.font));
    cairo_move_to(cr, x, y + it.asc);
    cairo_show_text(cr, u.c_str());
    if (it.font.flags & (F_UNDERLINE | F_STRIKE)) {
        int w = m.textWidth(it.font, it.text.c_str(), (int)it.text.size());
        FontMetrics fm = m.metrics(it.font);
        int thick = std::max(1, it.font.px / 16);
        int base = y + it.asc;
        if (it.font.flags & F_UNDERLINE) {
            int uy = base + std::max(1, fm.descent / 3);
            fillRect(cr, x, uy, w, thick, it.color);
        }
        if (it.font.flags & F_STRIKE) {
            int sy = base - std::max(2, fm.ascent * 3 / 10);
            fillRect(cr, x, sy, w, thick, it.color);
        }
    }
}

void paintPage(cairo_t *cr, int W, int H, const PaintState &st, const ImageDrawFn &drawImage) {
    const Layout &L = *st.layout;
    CairoMeasurer &m = *st.meas;
    const Theme &th = *st.theme;
    fillRect(cr, 0, 0, W, H, th.background);

    const int top = st.scrollY, bottom = st.scrollY + H;
    const int left = st.scrollX, right = st.scrollX + W;

    if (st.findOpen && st.matches && !st.matches->empty()) {
        for (size_t i = 0; i < st.matches->size(); i++) {
            const Match &mt = (*st.matches)[i];
            const Item &it = L.items[mt.item];
            if (it.y + it.h < top || it.y > bottom) continue;
            int x1 = mt.off == 0 ? 0 : m.textWidth(it.font, it.text.c_str(), mt.off);
            int x2 = m.textWidth(it.font, it.text.c_str(), mt.off + mt.len);
            Color c = ((int)i == st.curMatch) ? (st.dark ? 0x9a6b1f : 0xffc94d) : (st.dark ? 0x5c4b1e : 0xfff3a8);
            fillRect(cr, it.x + x1 - left, it.y - top, x2 - x1, it.h, c);
        }
    }
    if (st.hasSel) {
        std::vector<Rect> rects;
        selectionRects(L, m, st.selA, st.selB, rects);
        for (size_t i = 0; i < rects.size(); i++) {
            const Rect &r = rects[i];
            if (r.y + r.h < top || r.y > bottom) continue;
            fillRect(cr, r.x - left, r.y - top, r.w, r.h, th.selection);
        }
    }

    for (size_t i = 0; i < L.items.size(); i++) {
        const Item &it = L.items[i];
        if (it.y + it.h < top || it.y > bottom || it.x + it.w < left || it.x > right) continue;
        int x = it.x - left, y = it.y - top;
        switch (it.kind) {
            case IK_TEXT:
                drawText(cr, m, it, x, y);
                break;
            case IK_FILL:
                fillRect(cr, x, y, it.w, it.h, it.color);
                break;
            case IK_ROUND_FRAME:
                setColor(cr, it.color);
                cairo_set_line_width(cr, 1.0);
                roundPath(cr, x + 0.5, y + 0.5, x + it.w - 0.5, y + it.h - 0.5, 3.0);
                cairo_stroke(cr);
                break;
            case IK_ELLIPSE_FILL:
            case IK_ELLIPSE_FRAME: {
                double rx = (it.w + 1) / 2.0, ry = (it.h + 1) / 2.0;
                setColor(cr, it.color);
                cairo_save(cr);
                cairo_translate(cr, x + rx, y + ry);
                if (it.kind == IK_ELLIPSE_FILL) {
                    cairo_scale(cr, rx, ry);
                    cairo_arc(cr, 0, 0, 1.0, 0, 2 * M_PI);
                    cairo_fill(cr);
                } else {
                    cairo_scale(cr, rx - 0.5, ry - 0.5);
                    cairo_set_line_width(cr, 1.0 / std::max(0.5, std::min(rx, ry) - 0.5));
                    cairo_arc(cr, 0, 0, 1.0, 0, 2 * M_PI);
                    cairo_stroke(cr);
                }
                cairo_restore(cr);
                break;
            }
            case IK_CHECK:
                drawCheck(cr, x, y, it.w, it.color, it.aux != 0);
                break;
            case IK_IMAGE:
                if (drawImage && it.aux >= 0 && it.aux < (int)L.images.size())
                    drawImage(cr, L.images[it.aux], x, y, it.w, it.h);
                break;
        }
    }
}

}  // namespace mdr
