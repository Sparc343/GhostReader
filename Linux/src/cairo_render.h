// cairo_render.h - text measuring and page painting with Cairo (no GTK).
//
// Everything that decides how the page LOOKS lives here, so it can be tested
// without a window: the GTK front end only supplies a cairo_t to paint on.
#pragma once

#include <cairo.h>

#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "layout.h"

namespace mdr {

class CairoMeasurer : public Measurer {
public:
    CairoMeasurer();
    ~CairoMeasurer();

    // Font families for body text and code ("" = whatever Cairo picks).
    void setFaces(const std::string &body, const std::string &mono);

    cairo_scaled_font_t *font(const FontSpec &f);
    int textWidth(const FontSpec &f, const wchar_t *s, int n) override;
    FontMetrics metrics(const FontSpec &f) override;
    bool imageSize(const std::string &url, int &w, int &h) override {
        return imageHook ? imageHook(url, w, h) : false;
    }

    std::function<bool(const std::string &, int &, int &)> imageHook;

private:
    struct FontData {
        cairo_scaled_font_t *sf = NULL;
        FontMetrics met;
        int ascii[128];
        std::unordered_map<unsigned, int> other;
    };
    FontData &data(const FontSpec &f);
    int advance(FontData &d, unsigned cp);
    void clear();

    std::string bodyFace, monoFace;
    std::map<FontSpec, FontData> fonts;
    cairo_font_options_t *opts;
};

struct PaintState {
    const Layout *layout = NULL;
    CairoMeasurer *meas = NULL;
    const Theme *theme = NULL;
    bool dark = true;
    int scrollX = 0, scrollY = 0;
    bool hasSel = false;
    TextPos selA, selB;
    bool findOpen = false;
    const std::vector<Match> *matches = NULL;
    int curMatch = -1;
};

typedef std::function<void(cairo_t *, const std::string &url, int x, int y, int w, int h)> ImageDrawFn;

void setColor(cairo_t *cr, Color c);
void fillRect(cairo_t *cr, int x, int y, int w, int h, Color c);
void fillRoundRect(cairo_t *cr, double x0, double y0, double x1, double y1, double r, Color c);

// Paint the page (background, find highlights, selection, items) into a W x H area.
void paintPage(cairo_t *cr, int W, int H, const PaintState &st, const ImageDrawFn &drawImage);

}  // namespace mdr
