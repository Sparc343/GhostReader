#include "soft_text.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "embedded_fonts.h"

namespace mdr {

// ------------------------------------------------------------------- Face --

bool Face::ensureLoaded() {
    if (loaded) return true;
    if (failed) return false;
    if (!data) {
        int fd = open(path.c_str(), O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 64) {
            if (fd >= 0) close(fd);
            failed = true;
            return false;
        }
        void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (m == MAP_FAILED) {
            failed = true;
            return false;
        }
        data = (const uint8_t *)m;
        size = (size_t)st.st_size;
    }
    if (!ttf.load(data, size)) {
        failed = true;
        return false;
    }
    loaded = true;
    return true;
}

// ------------------------------------------------------------ FontLibrary --

FontLibrary &FontLibrary::get() {
    static FontLibrary lib;
    return lib;
}

static int slotIndex(bool bold, bool italic) { return (bold ? 1 : 0) | (italic ? 2 : 0); }

// Remember one face under its family.  `weight` decides between several faces that claim the same slot
// (Light / Regular / Medium ...): the one closest to 400 (or 700 for bold) wins.
struct FaceMeta {
    int weight;
};
static std::map<Face *, int> g_weight;

void FontLibrary::addFace(Face *f, const std::string &family, bool builtin) {
    bool bold = f->ttf.isBold(), italic = f->ttf.isItalic();
    int w = f->ttf.weight();
    if (f->ttf.width() != 5) return;  // condensed / expanded cuts are not offered as the normal face
    int idx = slotIndex(bold, italic);
    int target = bold ? 700 : 400;
    FamilyInfo *fam;
    std::map<std::string, FamilyInfo *>::iterator it = byName_.find(family);
    if (it == byName_.end()) {
        fam = new FamilyInfo();
        fam->name = family;
        fam->builtin = builtin;
        byName_[family] = fam;
        all_.push_back(fam);
    } else {
        fam = it->second;
    }
    if (f->ttf.isMonospace()) fam->mono = true;
    if (fam->slot[idx]) {
        int cur = g_weight[fam->slot[idx]];
        if (std::abs(cur - target) <= std::abs(w - target)) return;  // the existing one is at least as good
    }
    fam->slot[idx] = f;
    g_weight[f] = w;
}

void FontLibrary::loadBuiltin() {
    if (builtinLoaded_) return;
    builtinLoaded_ = true;
    size_t n = 0;
    const EmbeddedFont *ef = embeddedFonts(&n);
    for (size_t i = 0; i < n; i++) {
        Face *f = new Face();
        f->data = ef[i].data;
        f->size = ef[i].size;
        if (!f->ensureLoaded()) {
            delete f;
            continue;
        }
        faces_.push_back(f);
        addFace(f, f->ttf.family(), true);
    }
}

void FontLibrary::scanDir(const std::string &dir, int depth) {
    if (depth > 6) return;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        std::string p = dir + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scanDir(p, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            size_t l = p.size();
            if (l < 5) continue;
            const char *ext = p.c_str() + l - 4;
            if (strcasecmp(ext, ".ttf") != 0) continue;
            Face *f = new Face();
            f->path = p;
            if (!f->ensureLoaded()) {
                delete f;
                continue;
            }
            std::string fam = f->ttf.family();
            if (fam.empty()) {
                delete f;
                continue;
            }
            faces_.push_back(f);
            addFace(f, fam, false);
        }
    }
    closedir(d);
}

void FontLibrary::scanSystem() {
    if (scanned_) return;
    scanned_ = true;
    loadBuiltin();
    std::vector<std::string> dirs;
    dirs.push_back("/usr/share/fonts");
    dirs.push_back("/usr/local/share/fonts");
    dirs.push_back("/usr/X11R6/lib/X11/fonts");
    const char *home = getenv("HOME");
    const char *xdg = getenv("XDG_DATA_HOME");
    if (home) {
        dirs.push_back(std::string(home) + "/.fonts");
        dirs.push_back(std::string(xdg && *xdg ? xdg : (std::string(home) + "/.local/share").c_str()) + "/fonts");
    }
    for (size_t i = 0; i < dirs.size(); i++) scanDir(dirs[i], 0);
    sorted_ = false;
}

FamilyInfo *FontLibrary::builtinFamily(const char *name) {
    loadBuiltin();
    std::map<std::string, FamilyInfo *>::iterator it = byName_.find(name);
    return it == byName_.end() ? NULL : it->second;
}

FamilyInfo *FontLibrary::find(const std::string &name) {
    loadBuiltin();
    std::map<std::string, FamilyInfo *>::iterator it = byName_.find(name);
    if (it != byName_.end() && it->second->slot[0]) return it->second;
    if (!scanned_) {
        scanSystem();
        it = byName_.find(name);
        if (it != byName_.end() && it->second->slot[0]) return it->second;
    }
    return NULL;
}

const std::vector<FamilyInfo *> &FontLibrary::families() {
    scanSystem();
    if (!sorted_) {
        list_.clear();
        for (size_t i = 0; i < all_.size(); i++)
            if (all_[i]->slot[0]) list_.push_back(all_[i]);
        std::sort(list_.begin(), list_.end(), [](FamilyInfo *a, FamilyInfo *b) { return strcasecmp(a->name.c_str(), b->name.c_str()) < 0; });
        sorted_ = true;
    }
    return list_;
}

FamilyInfo *FontLibrary::fallback(int i) {
    static const char *names[] = {"DejaVu Sans", "DejaVu Serif", "DejaVu Sans Mono"};
    if (i < 0 || i >= 3) return NULL;
    return builtinFamily(names[i]);
}

// ----------------------------------------------------------- SoftMeasurer --

void SoftMeasurer::setFamilies(const std::string &body, const std::string &mono) {
    FontLibrary &lib = FontLibrary::get();
    body_ = body.empty() ? NULL : lib.find(body);
    if (!body_) body_ = lib.builtinFamily("DejaVu Serif");
    mono_ = mono.empty() ? NULL : lib.find(mono);
    if (!mono_) mono_ = lib.builtinFamily("DejaVu Sans Mono");
    bodyName_ = body_->name;
    monoName_ = mono_->name;
    fonts_.clear();
}

SoftMeasurer::FontData &SoftMeasurer::data(const FontSpec &f) {
    std::map<FontSpec, FontData>::iterator it = fonts_.find(f);
    if (it != fonts_.end()) return it->second;
    if (!body_) setFamilies("", "");
    FontData &d = fonts_[f];
    d.fam = (f.flags & F_MONO) ? mono_ : body_;
    bool bold = (f.flags & F_BOLD) != 0, italic = (f.flags & F_ITALIC) != 0;
    int want = slotIndex(bold, italic);
    Face *face = d.fam->slot[want];
    if (!face || !face->ensureLoaded()) {
        face = NULL;
        // Synthesize: prefer a face that already has the other property.
        static const int order[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 0, 3, 1}, {3, 1, 2, 0}};
        for (int k = 0; k < 4 && !face; k++) {
            Face *c = d.fam->slot[order[want][k]];
            if (c && c->ensureLoaded()) {
                face = c;
                int have = order[want][k];
                d.synthBold = bold && !(have & 1);
                d.synthItalic = italic && !(have & 2);
            }
        }
    }
    if (!face) {
        d.fam = FontLibrary::get().builtinFamily("DejaVu Serif");
        face = d.fam->slot[0];
        face->ensureLoaded();
    }
    d.primary = face;
    const double s = (double)f.px / face->ttf.unitsPerEm();
    d.met.ascent = (int)std::ceil(face->ttf.ascender() * s - 1e-6);
    d.met.descent = (int)std::ceil(face->ttf.descender() * s - 1e-6);
    return d;
}

const GlyphRef &SoftMeasurer::ref(const FontSpec &f, uint32_t cp) {
    FontData &d = data(f);
    std::unordered_map<uint32_t, GlyphRef>::iterator it = d.refs.find(cp);
    if (it != d.refs.end()) return it->second;
    GlyphRef r;
    r.synthItalic = d.synthItalic;
    r.synthBold = d.synthBold;
    bool nothing = cp < 32 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
                   cp == 0x2060 || cp == 0xFEFF || cp == 0xAD;
    if (nothing) {
        r.face = d.primary;
        r.draw = false;
        r.adv = 0;
        return d.refs[cp] = r;
    }
    uint32_t look = cp == 0xA0 ? 0x20 : cp;
    Face *face = d.primary;
    int gid = face->ttf.glyphIndex(look);
    if (gid == 0) {
        int idx = slotIndex((f.flags & F_BOLD) != 0, (f.flags & F_ITALIC) != 0);
        for (int i = 0; i < 3 && gid == 0; i++) {
            FamilyInfo *fam = FontLibrary::get().fallback(i);
            if (!fam) continue;
            Face *c = fam->slot[idx] ? fam->slot[idx] : fam->slot[0];
            if (!c || !c->ensureLoaded()) continue;
            int g = c->ttf.glyphIndex(look);
            if (g) {
                face = c;
                gid = g;
            }
        }
    }
    r.face = face;
    r.gid = gid;
    r.adv = (int)std::lround((double)face->ttf.advanceUnits(gid) * f.px / face->ttf.unitsPerEm());
    return d.refs[cp] = r;
}

int SoftMeasurer::textWidth(const FontSpec &f, const wchar_t *s, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) w += ref(f, (uint32_t)s[i]).adv;
    return w;
}

FontMetrics SoftMeasurer::metrics(const FontSpec &f) { return data(f).met; }

const gr::GlyphBitmap *SoftMeasurer::bitmap(const GlyphRef &r, int px) {
    if (!r.face || !r.draw) return NULL;
    uint64_t key = ((uint64_t)(uint32_t)r.gid << 24) | ((uint64_t)px << 1) | (r.synthItalic ? 1u : 0u);
    std::unordered_map<uint64_t, gr::GlyphBitmap>::iterator it = r.face->glyphs.find(key);
    if (it != r.face->glyphs.end()) return &it->second;
    gr::GlyphBitmap &b = r.face->glyphs[key];
    r.face->ttf.rasterize(r.gid, (double)px, r.synthItalic ? 0.21 : 0.0, b);
    return &b;
}

void SoftMeasurer::trimCaches() {
    FontLibrary &lib = FontLibrary::get();
    (void)lib;
    // Face::glyphs of every face is bounded by clearing when large; the faces are reachable through the
    // font data we hold.
    for (std::map<FontSpec, FontData>::iterator it = fonts_.begin(); it != fonts_.end(); ++it)
        if (it->second.primary && it->second.primary->glyphs.size() > 6000) it->second.primary->glyphs.clear();
}

}  // namespace mdr
