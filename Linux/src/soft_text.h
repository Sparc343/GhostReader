// soft_text.h - fonts, text measuring and glyph bitmaps without any library.
//
// FontLibrary knows the fonts built into the program and (on demand) the TrueType fonts installed on
// the system.  SoftMeasurer implements the layout engine's Measurer with whole-pixel glyph advances
// (like GDI), and hands out glyph bitmaps for painting.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "layout.h"
#include "ttf.h"

namespace mdr {

struct Face {
    gr::TTF ttf;
    const uint8_t *data = NULL;
    size_t size = 0;
    std::string path;  // empty for built-in fonts
    bool loaded = false, failed = false;
    std::unordered_map<uint64_t, gr::GlyphBitmap> glyphs;
    bool ensureLoaded();
};

struct FamilyInfo {
    std::string name;
    bool mono = false;
    bool builtin = false;
    Face *slot[4] = {NULL, NULL, NULL, NULL};  // regular, bold, italic, bold italic
};

class FontLibrary {
public:
    static FontLibrary &get();
    void loadBuiltin();
    // Look through the system font folders (once).  Called only when a non-built-in font is needed.
    void scanSystem();
    FamilyInfo *find(const std::string &name);  // built-in first, then installed fonts
    FamilyInfo *builtinFamily(const char *name);
    const std::vector<FamilyInfo *> &families();  // built-in + installed, sorted by name
    FamilyInfo *fallback(int i);                  // glyph fallback chain (built-in DejaVu families)

private:
    FontLibrary() {}
    void addFace(Face *f, const std::string &family, bool builtin);
    void scanDir(const std::string &dir, int depth);
    std::vector<FamilyInfo *> all_;
    std::map<std::string, FamilyInfo *> byName_;
    std::vector<Face *> faces_;
    bool builtinLoaded_ = false, scanned_ = false, sorted_ = false;
    std::vector<FamilyInfo *> list_;
};

struct GlyphRef {
    Face *face = NULL;
    int gid = 0;
    int adv = 0;
    bool synthItalic = false, synthBold = false;
    bool draw = true;  // false for characters with nothing to draw (spaces, controls)
};

class SoftMeasurer : public Measurer {
public:
    void setFamilies(const std::string &body, const std::string &mono);
    const std::string &bodyName() const { return bodyName_; }
    const std::string &monoName() const { return monoName_; }

    int textWidth(const FontSpec &f, const wchar_t *s, int n) override;
    FontMetrics metrics(const FontSpec &f) override;
    bool imageSize(const std::string &url, int &w, int &h) override { return imageHook ? imageHook(url, w, h) : false; }
    std::function<bool(const std::string &, int &, int &)> imageHook;

    const GlyphRef &ref(const FontSpec &f, uint32_t cp);
    const gr::GlyphBitmap *bitmap(const GlyphRef &r, int px);
    void trimCaches();  // call between frames

private:
    struct FontData {
        FamilyInfo *fam = NULL;
        Face *primary = NULL;
        bool synthItalic = false, synthBold = false;
        FontMetrics met;
        std::unordered_map<uint32_t, GlyphRef> refs;
    };
    FontData &data(const FontSpec &f);
    std::string bodyName_, monoName_;
    FamilyInfo *body_ = NULL, *mono_ = NULL;
    std::map<FontSpec, FontData> fonts_;
};

}  // namespace mdr
