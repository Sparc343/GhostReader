// soft_render.h - a tiny software renderer: a pixel buffer, anti-aliased shapes, text and pictures,
// plus the page painter (the same look as the Windows version).  No libraries.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "imgdecode.h"
#include "layout.h"
#include "soft_text.h"

namespace mdr {

struct Canvas {
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // 0x00RRGGBB
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;  // clip rectangle (x1/y1 exclusive)
    void resize(int W, int H);
    void resetClip() {
        cx0 = 0;
        cy0 = 0;
        cx1 = w;
        cy1 = h;
    }
    void setClip(int x0, int y0, int x1, int y1);  // intersected with the whole canvas
    uint32_t *row(int y) { return &px[(size_t)y * (size_t)w]; }
};

void fillRect(Canvas &c, int x, int y, int w, int h, Color col);
void blendRect(Canvas &c, int x, int y, int w, int h, Color col, int alpha);  // alpha 0..255
void fillRoundRect(Canvas &c, double x0, double y0, double x1, double y1, double r, Color col);
void strokeRoundRect(Canvas &c, double x0, double y0, double x1, double y1, double r, double lw, Color col);
void fillEllipse(Canvas &c, double cx, double cy, double rx, double ry, Color col);
void strokeEllipse(Canvas &c, double cx, double cy, double rx, double ry, Color col);
void hline(Canvas &c, int x0, int x1, int y, Color col);
void vline(Canvas &c, int x, int y0, int y1, Color col);
void frameRect(Canvas &c, int x, int y, int w, int h, Color col);  // 1px outline
// Draws `n` characters with the baseline at `baseline`; returns the advance width.
int drawText(Canvas &c, SoftMeasurer &m, const FontSpec &f, const wchar_t *s, int n, int x, int baseline, Color col);
// Straight-RGBA picture, alpha-blended.
void blitRGBA(Canvas &c, int x, int y, int w, int h, const uint8_t *rgba);
// Resample a picture to w x h (area averaging when shrinking, bilinear when enlarging).
void scaleRGBA(const gr::Image &src, int w, int h, std::vector<uint8_t> &out);

Color mixColor(Color a, Color b, int t255);  // a*(255-t) + b*t

struct PaintState {
    const Layout *layout = NULL;
    SoftMeasurer *meas = NULL;
    const Theme *theme = NULL;
    bool dark = true;
    int scrollX = 0, scrollY = 0;
    bool hasSel = false;
    TextPos selA, selB;
    bool findOpen = false;
    const std::vector<Match> *matches = NULL;
    int curMatch = -1;
};

typedef std::function<void(Canvas &, const std::string &url, int x, int y, int w, int h)> ImageDrawFn;

// Paint the page (background, find highlights, selection, items) into the canvas area (0,0,W,H).
void paintPage(Canvas &c, int W, int H, const PaintState &st, const ImageDrawFn &drawImage);

}  // namespace mdr
