// ttf.h - a small TrueType (glyf) reader and anti-aliased glyph rasterizer.
//
// No FreeType, no fontconfig: GhostReader reads the font files itself.  Only what a Markdown
// reader needs: character -> glyph, advance widths, vertical metrics, outlines -> coverage bitmaps.
// (CFF/OpenType-PostScript outlines are not supported; the built-in DejaVu fonts are TrueType.)
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gr {

struct GlyphBitmap {
    int left = 0;  // x offset of the bitmap's left edge from the pen position
    int top = 0;   // y offset of the bitmap's top edge ABOVE the baseline
    int w = 0, h = 0;
    std::vector<uint8_t> a;  // w*h coverage 0..255
};

class TTF {
public:
    // `data` must stay valid as long as the TTF object is used.
    bool load(const uint8_t *data, size_t size, int faceIndex = 0);

    int unitsPerEm() const { return upem_; }
    int ascender() const { return asc_; }    // font units, positive
    int descender() const { return desc_; }  // font units, positive (distance below the baseline)
    int numGlyphs() const { return numGlyphs_; }

    int glyphIndex(uint32_t cp) const;  // 0 = missing
    int advanceUnits(int gid) const;

    // Rasterize one glyph at `px` pixels per em.  `shear` slants the glyph (synthetic italic).
    bool rasterize(int gid, double px, double shear, GlyphBitmap &out) const;

    // Names (UTF-8): family (ID 16 or 1) and subfamily (ID 17 or 2).
    std::string family() const;
    std::string subfamily() const;
    bool isBold() const { return bold_; }
    bool isItalic() const { return italic_; }
    bool isMonospace() const { return mono_; }
    int weight() const { return weight_; }  // OS/2 usWeightClass (400 regular, 700 bold)
    int width() const { return width_; }    // OS/2 usWidthClass (5 = normal)

private:
    struct Pt {
        float x, y;
        bool on;
    };
    typedef std::vector<std::vector<Pt> > Contours;
    bool outline(int gid, Contours &out, int depth) const;
    bool findTable(const char *tag, uint32_t &off, uint32_t &len) const;
    std::string nameString(int id) const;

    const uint8_t *d_ = NULL;
    size_t n_ = 0;
    uint32_t glyf_ = 0, glyfLen_ = 0, loca_ = 0, hmtx_ = 0, cmap_ = 0, name_ = 0, nameLen_ = 0, dirOff_ = 0;
    int upem_ = 2048, asc_ = 0, desc_ = 0, numGlyphs_ = 0, numHM_ = 0, locaFmt_ = 0;
    uint32_t cmapSub_ = 0;
    int cmapFmt_ = 0;
    bool bold_ = false, italic_ = false, mono_ = false;
    int weight_ = 400, width_ = 5;
};

}  // namespace gr
