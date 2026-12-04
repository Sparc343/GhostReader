// main_gtk.cpp - GhostReader for Linux (GTK 3 + Cairo).
//
// A read-only Markdown viewer.  The page is drawn by our own code (cairo_render.cpp),
// exactly like the Windows version, so the two look the same.  Only the window, the
// menus and the dialogs are native GTK.
//
// All settings live in ONE file:  ~/.config/GhostReader/settings.conf

#include <cairo.h>
#include <fontconfig/fontconfig.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gdk/gdkkeysyms.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <pango/pango.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "cairo_render.h"
#include "embedded_fonts.h"
#include "embedded_icon.h"
#include "cmark-gfm-core-extensions.h"
#include "cmark-gfm.h"
#include "layout.h"

using namespace mdr;

static const char *kAppName = "GhostReader";
static const char *kVersion = "0.4.0";
static const int kScrollBarW = 10;

enum {
    IDM_OPEN = 100, IDM_RELOAD, IDM_CLOSE, IDM_BACK, IDM_FORWARD, IDM_EXIT, IDM_COPY, IDM_SELALL, IDM_FIND,
    IDM_FINDNEXT, IDM_FINDPREV, IDM_ZOOMIN, IDM_ZOOMOUT, IDM_ZOOMRESET, IDM_THEME, IDM_FULLSCREEN, IDM_NARROW,
    IDM_SETTINGS, IDM_ABOUT
};

// ------------------------------------------------------------- settings ----

enum { NCOLORS = 10 };

struct Prefs {
    bool dark = true;
    std::string bodyFace, codeFace;  // empty = pick the best installed font automatically
    int bodyPt = 12, codePt = 12;
    bool narrow = false;
    int narrowWidth = 760;
    bool hasColor[2][NCOLORS];  // [0] = dark theme, [1] = light theme: did the user change this color?
    Color color[2][NCOLORS];
    Prefs() {
        std::memset(hasColor, 0, sizeof hasColor);
        std::memset(color, 0, sizeof color);
    }
};

struct IRect {
    int left, top, right, bottom;
};

struct HistoryEntry {
    std::string path;
    int scrollY;
};

struct App {
    GtkWidget *win = NULL, *area = NULL, *entry = NULL, *menubar = NULL;
    std::map<int, GtkWidget *> items;

    std::string path;
    struct timespec lastWrite = {0, 0};
    off_t lastSize = 0;

    cmark_node *doc = NULL;
    Layout layout;
    CairoMeasurer meas;

    bool dark = true;
    Theme theme = Theme::dark();
    Options opt;
    double zoom = 1.0;
    int dpi = 96;
    int scale = 1;
    int fontPt = 12, codePt = 12;
    bool narrow = false;
    int narrowWidthPx = 760;
    std::string bodyFace, monoFace;

    int clientW = 0, clientH = 0;  // device pixels
    int scrollX = 0, scrollY = 0;

    bool hasSel = false;
    TextPos selA, selB;
    bool dragging = false, moved = false;
    int downX = 0, downY = 0, lastX = 0, lastY = 0;
    guint autoscrollId = 0;

    bool hoverV = false, hoverH = false, dragV = false, dragH = false;
    int dragOffset = 0;

    bool findOpen = false;
    std::wstring findText;
    std::vector<Match> matches;
    int curMatch = -1;

    std::vector<HistoryEntry> back, forward;

    bool fullscreen = false, maximized = false;
    int normX = -1, normY = -1, normW = 1000, normH = 800;
    double zoomAccum = 0;
    int cursorKind = -1;
    bool syncingMenu = false;  // true while we set menu checkmarks from code

    Prefs prefs;
};
static App g;

static std::string configPath() {
    const char *base = g_get_user_config_dir();
    return std::string(base ? base : ".") + "/GhostReader/settings.conf";
}

static const char *kGroup = "GhostReader";
static const char *kColorKeys[NCOLORS] = {"Background", "Text",        "Headings",     "Links",  "Code",
                                          "BlockQuotes", "TableLines", "TableStripes", "Rules", "Selection"};
static const char *kColorLabels[NCOLORS] = {"Background",   "Text",         "Headings",    "Links",
                                            "Code",         "Block quotes", "Table lines", "Table stripes",
                                            "Rules and borders", "Selection"};

static Color &themeColorRef(Theme &t, int i) {
    switch (i) {
        case 0: return t.background;
        case 1: return t.text;
        case 2: return t.heading;
        case 3: return t.link;
        case 4: return t.code;
        case 5: return t.quote;
        case 6: return t.grid;
        case 7: return t.stripe;
        case 8: return t.separator;
        default: return t.selection;
    }
}

static Theme effectiveTheme(bool dark) {
    Theme t = dark ? Theme::dark() : Theme::light();
    int which = dark ? 0 : 1;
    for (int i = 0; i < NCOLORS; i++)
        if (g.prefs.hasColor[which][i]) themeColorRef(t, i) = g.prefs.color[which][i];
    return t;
}

static std::string colorKey(int which, int i) { return std::string(which == 0 ? "DarkColor" : "LightColor") + kColorKeys[i]; }

static int kfInt(GKeyFile *kf, const char *key, int def) {
    GError *e = NULL;
    int v = g_key_file_get_integer(kf, kGroup, key, &e);
    if (e) {
        g_error_free(e);
        return def;
    }
    return v;
}

static std::string kfStr(GKeyFile *kf, const char *key) {
    gchar *s = g_key_file_get_string(kf, kGroup, key, NULL);
    std::string r = s ? s : "";
    g_free(s);
    return r;
}

static int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void loadPrefs(GKeyFile *kf) {
    Prefs &p = g.prefs;
    p = Prefs();
    p.dark = kfInt(kf, "DarkTheme", 1) != 0;
    p.bodyFace = kfStr(kf, "BodyFont");
    p.codeFace = kfStr(kf, "CodeFont");
    p.bodyPt = clampInt(kfInt(kf, "BodyPt", 12), 6, 72);
    p.codePt = clampInt(kfInt(kf, "CodePt", 12), 6, 72);
    p.narrow = kfInt(kf, "Narrow", 0) != 0;
    p.narrowWidth = clampInt(kfInt(kf, "NarrowWidth", 760), 300, 3000);
    for (int w = 0; w < 2; w++) {
        for (int i = 0; i < NCOLORS; i++) {
            std::string s = kfStr(kf, colorKey(w, i).c_str());
            unsigned v = 0;
            if (!s.empty() && std::sscanf(s.c_str(), "#%x", &v) == 1) {
                p.hasColor[w][i] = true;
                p.color[w][i] = (Color)(v & 0xFFFFFF);
            }
        }
    }
    g.zoom = clampInt(kfInt(kf, "Zoom", 100), 40, 400) / 100.0;
}

static void savePrefs() {
    GKeyFile *kf = g_key_file_new();
    const Prefs &p = g.prefs;
    g_key_file_set_integer(kf, kGroup, "DarkTheme", p.dark ? 1 : 0);
    if (!p.bodyFace.empty()) g_key_file_set_string(kf, kGroup, "BodyFont", p.bodyFace.c_str());
    if (!p.codeFace.empty()) g_key_file_set_string(kf, kGroup, "CodeFont", p.codeFace.c_str());
    g_key_file_set_integer(kf, kGroup, "BodyPt", p.bodyPt);
    g_key_file_set_integer(kf, kGroup, "CodePt", p.codePt);
    g_key_file_set_integer(kf, kGroup, "Narrow", p.narrow ? 1 : 0);
    g_key_file_set_integer(kf, kGroup, "NarrowWidth", p.narrowWidth);
    for (int w = 0; w < 2; w++) {
        for (int i = 0; i < NCOLORS; i++) {
            if (!p.hasColor[w][i]) continue;  // no entry = follow the built-in default
            char buf[16];
            std::snprintf(buf, sizeof buf, "#%06X", (unsigned)(p.color[w][i] & 0xFFFFFF));
            g_key_file_set_string(kf, kGroup, colorKey(w, i).c_str(), buf);
        }
    }
    g_key_file_set_integer(kf, kGroup, "Zoom", (int)std::lround(g.zoom * 100));
    g_key_file_set_integer(kf, kGroup, "WinX", g.normX);
    g_key_file_set_integer(kf, kGroup, "WinY", g.normY);
    g_key_file_set_integer(kf, kGroup, "WinW", g.normW);
    g_key_file_set_integer(kf, kGroup, "WinH", g.normH);
    g_key_file_set_integer(kf, kGroup, "Maximized", g.maximized ? 1 : 0);

    gsize len = 0;
    gchar *data = g_key_file_to_data(kf, &len, NULL);
    std::string path = configPath();
    gchar *dir = g_path_get_dirname(path.c_str());
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    if (data) g_file_set_contents(path.c_str(), data, (gssize)len, NULL);
    g_free(data);
    g_key_file_free(kf);
}

// ----------------------------------------------------------------- fonts ---

static bool faceExists(const char *face) {
    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)face);
    FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, (char *)0);
    FcFontSet *fs = FcFontList(NULL, pat, os);
    bool found = fs && fs->nfont > 0;
    if (fs) FcFontSetDestroy(fs);
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    return found;
}

static std::string pickFace(const std::string &wanted, const char *const *candidates) {
    if (!wanted.empty() && faceExists(wanted.c_str())) return wanted;
    for (int i = 0; candidates[i]; i++)
        if (faceExists(candidates[i])) return candidates[i];
    return candidates[0];
}

// --------------------------------------------------------------- utilities -

static void redraw() {
    if (g.area) gtk_widget_queue_draw(g.area);
}

static std::string dirOf(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? "" : p.substr(0, s + 1);
}
static std::string fileNameOf(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
static std::string lowerCopy(std::string s) {
    for (size_t i = 0; i < s.size(); i++) s[i] = (char)g_ascii_tolower(s[i]);
    return s;
}
static std::string extOf(const std::string &p) {
    std::string f = fileNameOf(p);
    size_t d = f.find_last_of('.');
    return d == std::string::npos ? "" : lowerCopy(f.substr(d));
}
static bool startsWithNoCase(const std::string &s, const char *prefix) {
    size_t n = std::strlen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++)
        if (g_ascii_tolower(s[i]) != g_ascii_tolower(prefix[i])) return false;
    return true;
}
static std::string percentDecode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && g_ascii_isxdigit(s[i + 1]) && g_ascii_isxdigit(s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            o.push_back((char)strtol(hex, NULL, 16));
            i += 2;
        } else {
            o.push_back(s[i]);
        }
    }
    return o;
}
static std::string fullPathOf(const std::string &p) {
    gchar *c = g_canonicalize_filename(p.c_str(), NULL);
    std::string r = c ? c : p;
    g_free(c);
    return r;
}

static void messageBox(GtkMessageType type, const std::string &text) {
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(g.win), GTK_DIALOG_MODAL, type, GTK_BUTTONS_OK, "%s", text.c_str());
    gtk_window_set_title(GTK_WINDOW(d), kAppName);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

// ------------------------------------------------------------------- files -

static bool validUtf8(const std::string &s) { return g_utf8_validate(s.data(), (gssize)s.size(), NULL) != FALSE; }

static std::string utf16ToUtf8(const std::string &b, size_t start, bool bigEndian) {
    std::string out;
    size_t n = (b.size() - start) / 2;
    std::vector<unsigned> u(n);
    for (size_t i = 0; i < n; i++) {
        unsigned char a = (unsigned char)b[start + 2 * i], c = (unsigned char)b[start + 2 * i + 1];
        u[i] = bigEndian ? ((a << 8) | c) : ((c << 8) | a);
    }
    for (size_t i = 0; i < n; i++) {
        unsigned cp = u[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            i++;
        }
        char buf[8];
        int len = g_unichar_to_utf8((gunichar)cp, buf);
        out.append(buf, (size_t)len);
    }
    return out;
}

static bool readWholeFile(const std::string &path, std::string &out) {
    GStatBuf st;
    if (g_stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 256LL * 1024 * 1024) return false;
    gchar *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path.c_str(), &data, &len, NULL)) return false;
    std::string buf(data, len);
    g_free(data);
    if (buf.size() >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        out = buf.substr(3);
    } else if (buf.size() >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE) {
        out = utf16ToUtf8(buf, 2, false);
    } else if (buf.size() >= 2 && (unsigned char)buf[0] == 0xFE && (unsigned char)buf[1] == 0xFF) {
        out = utf16ToUtf8(buf, 2, true);
    } else if (validUtf8(buf)) {
        out = buf;
    } else {
        // not UTF-8: treat it as Windows-1252 (the usual "ANSI" text file)
        gsize br = 0, bw = 0;
        gchar *conv = g_convert(buf.data(), (gssize)buf.size(), "UTF-8", "CP1252", &br, &bw, NULL);
        if (!conv) conv = g_convert(buf.data(), (gssize)buf.size(), "UTF-8", "ISO-8859-1", &br, &bw, NULL);
        if (conv) {
            out.assign(conv, bw);
            g_free(conv);
        } else {
            out = buf;
        }
    }
    return true;
}

static bool getFileStamp(const std::string &path, struct timespec &ts, off_t &size) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    ts = st.st_mtim;
    size = st.st_size;
    return true;
}

// ----------------------------------------------------------------- layout --

static int maxScrollY() { return std::max(0, g.layout.contentH - g.clientH); }
static int maxScrollX() { return std::max(0, g.layout.contentW - g.clientW); }

static void clampScroll() {
    g.scrollY = std::min(std::max(0, g.scrollY), maxScrollY());
    g.scrollX = std::min(std::max(0, g.scrollX), maxScrollX());
}

static void computeOptions() {
    double dpiScale = g.dpi / 96.0;
    g.opt.bodyPx = std::max(6, (int)std::lround(g.fontPt * g.dpi / 72.0 * g.zoom));
    g.opt.codePx = std::max(6, (int)std::lround(g.codePt * g.dpi / 72.0 * g.zoom));
    g.opt.pageLeft = (int)std::lround(5 * dpiScale);
    g.opt.pageRight = (int)std::lround((5 + kScrollBarW + 2) * dpiScale);
    g.opt.pageTop = (int)std::lround(13 * dpiScale);
    g.opt.pageBottom = (int)std::lround(24 * dpiScale);
    g.opt.imageScale = dpiScale * g.zoom;
    g.opt.maxTextWidth = g.narrow ? (int)std::lround(g.narrowWidthPx * dpiScale * g.zoom) : 0;
}

static void clearSelection() {
    g.hasSel = false;
    g.selA = g.selB = TextPos();
}

static void recomputeFind() {
    g.matches.clear();
    g.curMatch = -1;
    if (g.findOpen && !g.findText.empty()) findAll(g.layout, g.findText, g.matches);
}

static void relayout() {
    if (!g.doc || g.clientW <= 0) return;
    computeOptions();
    buildLayout(g.layout, g.doc, g.meas, g.theme, g.opt, g.clientW);
    clearSelection();
    recomputeFind();
    clampScroll();
}

static void relayoutKeepPosition() {
    double ratio = g.layout.contentH > 0 ? (double)g.scrollY / g.layout.contentH : 0;
    relayout();
    g.scrollY = (int)(ratio * g.layout.contentH);
    clampScroll();
    redraw();
}

static void parseSource(const std::string &src) {
    if (g.doc) {
        cmark_node_free(g.doc);
        g.doc = NULL;
    }
    cmark_parser *p = cmark_parser_new(CMARK_OPT_DEFAULT | CMARK_OPT_VALIDATE_UTF8);
    static const char *names[] = {"table", "strikethrough", "autolink", "tasklist"};
    for (int i = 0; i < 4; i++) {
        cmark_syntax_extension *ext = cmark_find_syntax_extension(names[i]);
        if (ext) cmark_parser_attach_syntax_extension(p, ext);
    }
    cmark_parser_feed(p, src.data(), src.size());
    g.doc = cmark_parser_finish(p);
    cmark_parser_free(p);
}

static void updateTitle() {
    std::string t;
    if (g.path.empty()) t = kAppName;
    else t = fileNameOf(g.path) + " - " + kAppName;
    if (g.findOpen && !g.findText.empty()) {
        if (g.matches.empty()) t += "   [no matches]";
        else t += "   [" + std::to_string(g.curMatch + 1) + " of " + std::to_string(g.matches.size()) + "]";
    }
    if (g.win) gtk_window_set_title(GTK_WINDOW(g.win), t.c_str());
}

static void updateMenuState() {
    bool has = !g.path.empty();
    if (g.items.count(IDM_RELOAD)) gtk_widget_set_sensitive(g.items[IDM_RELOAD], has);
    if (g.items.count(IDM_CLOSE)) gtk_widget_set_sensitive(g.items[IDM_CLOSE], has);
    if (g.items.count(IDM_BACK)) gtk_widget_set_sensitive(g.items[IDM_BACK], !g.back.empty());
    if (g.items.count(IDM_FORWARD)) gtk_widget_set_sensitive(g.items[IDM_FORWARD], !g.forward.empty());
}

static void updateMenuChecks() {
    struct C {
        int id;
        bool on;
    } cs[] = {{IDM_THEME, g.dark}, {IDM_FULLSCREEN, g.fullscreen}, {IDM_NARROW, g.narrow}};
    // GTK emits "activate" for the item when its checkmark is changed from code, so the menu
    // handler must ignore that (otherwise it would run the command again, endlessly).
    g.syncingMenu = true;
    for (size_t i = 0; i < 3; i++)
        if (g.items.count(cs[i].id)) gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(g.items[cs[i].id]), cs[i].on);
    g.syncingMenu = false;
}

static void clearImages();

static const char *kWelcome =
    "# GhostReader\n\n"
    "Open a Markdown file with **Ctrl+O**, or drop one onto this window.\n\n"
    "- **Ctrl + mouse wheel** or **Ctrl +** / **Ctrl -** to zoom\n"
    "- **Ctrl+F** to find, **F3** for the next match\n"
    "- **Ctrl+T** switches between the dark and light theme\n"
    "- **F11** toggles full screen\n"
    "- **Ctrl+W** closes the document and returns to this page\n"
    "- **Ctrl+,** opens Settings: fonts, colors, theme and reading column\n"
    "- **F5** reloads; the page also reloads by itself when the file changes\n";

static void showText(const std::string &src, const std::string &path, bool keepScroll) {
    double ratio = 0;
    if (keepScroll && g.layout.contentH > 0) ratio = (double)g.scrollY / (double)g.layout.contentH;
    parseSource(src);
    g.path = path;
    if (!path.empty()) getFileStamp(path, g.lastWrite, g.lastSize);
    clearImages();
    relayout();
    g.scrollY = keepScroll ? (int)(ratio * g.layout.contentH) : 0;
    if (!keepScroll) g.scrollX = 0;
    clampScroll();
    updateTitle();
    updateMenuState();
    redraw();
}

static void closeDocument() {
    if (g.path.empty()) return;
    g.back.clear();
    g.forward.clear();
    showText(kWelcome, "", false);
}

static bool loadFile(const std::string &pathIn, bool keepScroll, bool recordHistory) {
    std::string path = fullPathOf(pathIn);
    std::string src;
    if (!readWholeFile(path, src)) return false;
    if (recordHistory && !g.path.empty() && g.path != path) {
        HistoryEntry e = {g.path, g.scrollY};
        g.back.push_back(e);
        g.forward.clear();
    }
    showText(src, path, keepScroll);
    return true;
}

// -------------------------------------------------------------- scrolling --

static void setScroll(int x, int y) {
    int ox = g.scrollX, oy = g.scrollY;
    g.scrollX = x;
    g.scrollY = y;
    clampScroll();
    if (ox != g.scrollX || oy != g.scrollY) redraw();
}
static void scrollBy(int dx, int dy) { setScroll(g.scrollX + dx, g.scrollY + dy); }
static int lineStep() { return std::max(16, g.opt.bodyPx * 2); }

static bool vBar(IRect &track, IRect &thumb) {
    if (maxScrollY() <= 0) return false;
    bool h = maxScrollX() > 0;
    int bw = kScrollBarW * g.scale;
    track.left = g.clientW - bw;
    track.right = g.clientW;
    track.top = 0;
    track.bottom = g.clientH - (h ? bw : 0);
    int len = track.bottom - track.top;
    int tl = std::max(40, (int)((double)len * g.clientH / g.layout.contentH));
    tl = std::min(tl, len);
    int pos = (int)((double)(len - tl) * g.scrollY / maxScrollY());
    thumb = track;
    thumb.top = track.top + pos;
    thumb.bottom = thumb.top + tl;
    return true;
}

static bool hBar(IRect &track, IRect &thumb) {
    if (maxScrollX() <= 0) return false;
    bool v = maxScrollY() > 0;
    int bw = kScrollBarW * g.scale;
    track.top = g.clientH - bw;
    track.bottom = g.clientH;
    track.left = 0;
    track.right = g.clientW - (v ? bw : 0);
    int len = track.right - track.left;
    int tl = std::max(40, (int)((double)len * g.clientW / g.layout.contentW));
    tl = std::min(tl, len);
    int pos = (int)((double)(len - tl) * g.scrollX / maxScrollX());
    thumb = track;
    thumb.left = track.left + pos;
    thumb.right = thumb.left + tl;
    return true;
}

static bool ptIn(const IRect &r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

// -------------------------------------------------------------------- find -

static void ensureVisible(int y, int h) {
    if (y < g.scrollY + 20) setScroll(g.scrollX, y - g.clientH / 3);
    else if (y + h > g.scrollY + g.clientH - 20) setScroll(g.scrollX, y - g.clientH / 3);
}

static void gotoMatch(int idx) {
    if (g.matches.empty()) return;
    int n = (int)g.matches.size();
    g.curMatch = ((idx % n) + n) % n;
    const Match &m = g.matches[g.curMatch];
    const Item &it = g.layout.items[m.item];
    int x1 = m.off == 0 ? 0 : g.meas.textWidth(it.font, it.text.c_str(), m.off);
    ensureVisible(it.y, it.h);
    if (it.x + x1 < g.scrollX || it.x + x1 > g.scrollX + g.clientW - 40) setScroll(std::max(0, it.x + x1 - 60), g.scrollY);
    updateTitle();
    redraw();
}

static void runFind(bool jumpFromTop) {
    recomputeFind();
    if (!g.matches.empty()) {
        int chosen = 0;
        if (!jumpFromTop) {
            for (size_t i = 0; i < g.matches.size(); i++) {
                const Item &it = g.layout.items[g.matches[i].item];
                if (it.y + it.h >= g.scrollY) {
                    chosen = (int)i;
                    break;
                }
            }
        }
        gotoMatch(chosen);
    } else {
        updateTitle();
        redraw();
    }
}

static std::wstring entryText() {
    const char *t = gtk_entry_get_text(GTK_ENTRY(g.entry));
    return utf8ToWide(t, std::strlen(t));
}

static void layoutFindBox() {
    if (!g.entry) return;
    int cw = g.clientW / std::max(1, g.scale);
    gtk_widget_set_size_request(g.entry, std::min(300, std::max(120, cw - 40)), -1);
}

static void openFind() {
    g.findOpen = true;
    layoutFindBox();
    gtk_widget_show(g.entry);
    gtk_widget_grab_focus(g.entry);
    gtk_editable_select_region(GTK_EDITABLE(g.entry), 0, -1);
    g.findText = entryText();
    runFind(false);
}

static void closeFind() {
    g.findOpen = false;
    gtk_widget_hide(g.entry);
    g.matches.clear();
    g.curMatch = -1;
    gtk_widget_grab_focus(g.area);
    updateTitle();
    redraw();
}

static void onEntryChanged(GtkEditable *, gpointer) {
    g.findText = entryText();
    runFind(false);
}

// --------------------------------------------------------------- clipboard -

static void copySelection() {
    if (!g.hasSel) return;
    std::wstring t = selectedText(g.layout, g.selA, g.selB);
    if (t.empty()) return;
    std::string u = wideToUtf8(t);
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), u.c_str(), (gint)u.size());
}

static void selectAll() {
    TextPos a, b;
    if (startOfText(g.layout, a) && endOfText(g.layout, b)) {
        g.selA = a;
        g.selB = b;
        g.hasSel = true;
        redraw();
    }
}

// ------------------------------------------------------------------ images -
// Pictures are loaded with gdk-pixbuf (PNG, JPEG, GIF [first frame], BMP, TIFF, ... whatever
// the system has loaders for).

struct ImageEntry {
    GdkPixbuf *pix = NULL;  // NULL = could not be loaded
    int w = 0, h = 0;
    GdkPixbuf *scaled = NULL;
    int sw = 0, sh = 0;
};
static std::map<std::string, ImageEntry> g_images;

static void clearImages() {
    for (std::map<std::string, ImageEntry>::iterator it = g_images.begin(); it != g_images.end(); ++it) {
        if (it->second.scaled) g_object_unref(it->second.scaled);
        if (it->second.pix) g_object_unref(it->second.pix);
    }
    g_images.clear();
}

static bool resolveImagePath(const std::string &url, std::string &out) {
    if (g.path.empty()) return false;
    std::string u = url;
    if (startsWithNoCase(u, "http://") || startsWithNoCase(u, "https://") || startsWithNoCase(u, "ftp://") ||
        startsWithNoCase(u, "data:"))
        return false;  // remote pictures are not fetched
    size_t q = u.find_first_of("?#");
    if (q != std::string::npos) u = u.substr(0, q);
    if (startsWithNoCase(u, "file://")) u = u.substr(7);
    u = percentDecode(u);
    if (u.empty()) return false;
    std::string full = u[0] == '/' ? u : dirOf(g.path) + u;
    full = fullPathOf(full);
    GStatBuf st;
    if (g_stat(full.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) return false;
    out = full;
    return true;
}

static bool imageInfo(const std::string &url, int &w, int &h) {
    std::map<std::string, ImageEntry>::iterator it = g_images.find(url);
    if (it == g_images.end()) {
        ImageEntry e;
        std::string path;
        if (resolveImagePath(url, path)) {
            GdkPixbuf *pb = gdk_pixbuf_new_from_file(path.c_str(), NULL);
            if (pb) {
                e.pix = pb;
                e.w = gdk_pixbuf_get_width(pb);
                e.h = gdk_pixbuf_get_height(pb);
            }
        }
        it = g_images.insert(std::make_pair(url, e)).first;  // failures are cached too
    }
    if (!it->second.pix || it->second.w <= 0 || it->second.h <= 0) return false;
    w = it->second.w;
    h = it->second.h;
    return true;
}

static void drawImage(cairo_t *cr, const std::string &url, int x, int y, int w, int h) {
    std::map<std::string, ImageEntry>::iterator it = g_images.find(url);
    if (it == g_images.end() || !it->second.pix || w <= 0 || h <= 0) return;
    ImageEntry &e = it->second;
    if (!e.scaled || e.sw != w || e.sh != h) {
        if (e.scaled) {
            g_object_unref(e.scaled);
            e.scaled = NULL;
        }
        if ((long long)w * h > 100LL * 1000 * 1000) return;
        e.scaled = gdk_pixbuf_scale_simple(e.pix, w, h, (long long)w * h <= 3000000 ? GDK_INTERP_HYPER : GDK_INTERP_BILINEAR);
        e.sw = w;
        e.sh = h;
    }
    if (!e.scaled) return;
    gdk_cairo_set_source_pixbuf(cr, e.scaled, x, y);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

// ------------------------------------------------------------------- links -

static void scrollToAnchor(const std::string &frag) {
    std::string f = lowerCopy(percentDecode(frag));
    std::map<std::string, int>::iterator it = g.layout.anchors.find(f);
    if (it != g.layout.anchors.end()) setScroll(g.scrollX, it->second - g.opt.pageTop);
}

static void openExternal(const std::string &uri) {
    GError *err = NULL;
    gtk_show_uri_on_window(GTK_WINDOW(g.win), uri.c_str(), GDK_CURRENT_TIME, &err);
    if (err) g_error_free(err);
}

static void activateLink(const std::string &url) {
    if (url.empty()) return;
    if (url[0] == '#') {
        scrollToAnchor(url.substr(1));
        return;
    }
    if (startsWithNoCase(url, "http://") || startsWithNoCase(url, "https://") || startsWithNoCase(url, "mailto:")) {
        openExternal(url);
        return;
    }
    std::string u = url, frag;
    size_t hash = u.find('#');
    if (hash != std::string::npos) {
        frag = u.substr(hash + 1);
        u = u.substr(0, hash);
    }
    if (startsWithNoCase(u, "file://")) u = u.substr(7);
    u = percentDecode(u);
    if (u.empty()) {
        if (!frag.empty()) scrollToAnchor(frag);
        return;
    }
    std::string full = fullPathOf(u[0] == '/' ? u : dirOf(g.path) + u);
    if (g_file_test(full.c_str(), G_FILE_TEST_EXISTS) == FALSE) {
        messageBox(GTK_MESSAGE_INFO, "Cannot find:\n" + full);
        return;
    }
    std::string ext = extOf(full);
    if (ext == ".md" || ext == ".markdown" || ext == ".mdown" || ext == ".txt") {
        if (loadFile(full, false, true) && !frag.empty()) scrollToAnchor(frag);
        return;
    }
    static const char *safe[] = {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".svg", ".pdf", NULL};
    for (int i = 0; safe[i]; i++) {
        if (ext == safe[i]) {
            gchar *uri = g_filename_to_uri(full.c_str(), NULL, NULL);
            if (uri) {
                openExternal(uri);
                g_free(uri);
            }
            return;
        }
    }
    messageBox(GTK_MESSAGE_WARNING,
               "This link points to a file type that is not opened from inside a document "
               "(for safety, only Markdown, text, images and PDFs are).");
}

static void goBack() {
    if (g.back.empty()) return;
    HistoryEntry cur = {g.path, g.scrollY};
    HistoryEntry e = g.back.back();
    g.back.pop_back();
    if (loadFile(e.path, false, false)) {
        g.forward.push_back(cur);
        setScroll(0, e.scrollY);
        updateMenuState();
    }
}

static void goForward() {
    if (g.forward.empty()) return;
    HistoryEntry cur = {g.path, g.scrollY};
    HistoryEntry e = g.forward.back();
    g.forward.pop_back();
    if (loadFile(e.path, false, false)) {
        g.back.push_back(cur);
        setScroll(0, e.scrollY);
        updateMenuState();
    }
}

// -------------------------------------------------------------------- misc -

static void openDialog() {
    GtkWidget *d = gtk_file_chooser_dialog_new("Open", GTK_WINDOW(g.win), GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel",
                                               GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    GtkFileFilter *md = gtk_file_filter_new();
    gtk_file_filter_set_name(md, "Markdown and text (*.md, *.markdown, *.mdown, *.txt)");
    const char *pats[] = {"*.md", "*.markdown", "*.mdown", "*.txt", "*.MD", "*.MARKDOWN", "*.MDOWN", "*.TXT"};
    for (size_t i = 0; i < 8; i++) gtk_file_filter_add_pattern(md, pats[i]);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), md);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "All files");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), all);
    std::string dir = dirOf(g.path);
    if (!dir.empty()) gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dir.c_str());
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        gchar *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        std::string file = f ? f : "";
        g_free(f);
        gtk_widget_destroy(d);
        if (!file.empty() && !loadFile(file, false, true)) messageBox(GTK_MESSAGE_ERROR, "Could not read that file.");
        return;
    }
    gtk_widget_destroy(d);
}

static void setZoom(double z) {
    z = std::min(4.0, std::max(0.4, z));
    if (std::fabs(z - g.zoom) < 1e-6) return;
    g.zoom = z;
    relayoutKeepPosition();
}

// Make the reader match g.prefs (fonts, theme, reading column) and redraw.
static void applyPrefs(bool doRedraw) {
    const Prefs &p = g.prefs;
    g.dark = p.dark;
    g.narrow = p.narrow;
    g.narrowWidthPx = p.narrowWidth;
    g.fontPt = p.bodyPt;
    g.codePt = p.codePt;
    static const char *bodyCandidates[] = {"Noto Serif", "DejaVu Serif", "Cambria", "Georgia", "Times New Roman", "Liberation Serif", NULL};
    static const char *monoCandidates[] = {"DejaVu Sans Mono", "Consolas", "Lucida Console", "Courier New", "Liberation Mono", NULL};
    g.bodyFace = pickFace(p.bodyFace, bodyCandidates);
    g.monoFace = pickFace(p.codeFace, monoCandidates);
    g.meas.setFaces(g.bodyFace, g.monoFace);
    g.theme = effectiveTheme(p.dark);
    updateMenuChecks();

    if (g.entry) {  // find box colors follow the theme
        static GtkCssProvider *css = NULL;
        if (!css) {
            css = gtk_css_provider_new();
            gtk_style_context_add_provider(gtk_widget_get_style_context(g.entry), GTK_STYLE_PROVIDER(css),
                                           GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        }
        Color bg = g.dark ? g.theme.stripe : 0xffffff;
        char buf[256];
        std::snprintf(buf, sizeof buf, "entry { background: #%06X; color: #%06X; caret-color: #%06X; }", (unsigned)bg,
                      (unsigned)g.theme.text, (unsigned)g.theme.text);
        gtk_css_provider_load_from_data(css, buf, -1, NULL);
    }
    if (doRedraw) relayoutKeepPosition();
}

static void toggleTheme() {
    g.prefs.dark = !g.prefs.dark;
    applyPrefs(true);
}
static void toggleNarrow() {
    g.prefs.narrow = !g.prefs.narrow;
    applyPrefs(true);
}
static void toggleFullscreen() {
    if (!g.fullscreen) gtk_window_fullscreen(GTK_WINDOW(g.win));
    else gtk_window_unfullscreen(GTK_WINDOW(g.win));
}

static void showAbout() {
    gtk_show_about_dialog(GTK_WINDOW(g.win), "program-name", kAppName, "version", kVersion, "copyright",
                          "\xC2\xA9 2026 Sparc343", "comments",
                          "A read-only Markdown viewer, inspired by KDE GhostWriter.\n\n"
                          "Markdown parsing: cmark-gfm (BSD-2-Clause).\n"
                          "Built-in fonts: DejaVu (free license).\n\n"
                          "Settings are stored in one file:\n~/.config/GhostReader/settings.conf\n"
                          "(Settings > Preferences, or Ctrl+,)",
                          NULL);
}

// ---------------------------------------------------------- settings window -

enum { RESP_RESTORE = 1 };

struct SettingsUI {
    GtkWidget *dlg, *darkRadio, *lightRadio, *bodyLabel, *codeLabel, *colorFrame, *narrowCheck, *widthSpin;
    GtkWidget *colorBtn[NCOLORS];
    bool updating;
};
static SettingsUI su;

static void refreshSettingsControls() {
    su.updating = true;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g.prefs.dark ? su.darkRadio : su.lightRadio), TRUE);
    std::string b = g.bodyFace + ",  " + std::to_string(g.prefs.bodyPt) + " pt";
    std::string c = g.monoFace + ",  " + std::to_string(g.prefs.codePt) + " pt";
    gtk_label_set_text(GTK_LABEL(su.bodyLabel), b.c_str());
    gtk_label_set_text(GTK_LABEL(su.codeLabel), c.c_str());
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(su.narrowCheck), g.prefs.narrow);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(su.widthSpin), g.prefs.narrowWidth);
    gtk_widget_set_sensitive(su.widthSpin, g.prefs.narrow);
    gtk_frame_set_label(GTK_FRAME(su.colorFrame), g.prefs.dark ? "Colors (dark theme)" : "Colors (light theme)");
    Theme t = effectiveTheme(g.prefs.dark);
    for (int i = 0; i < NCOLORS; i++) {
        Color v = themeColorRef(t, i);
        GdkRGBA rgba = {((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0, (v & 255) / 255.0, 1.0};
        gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(su.colorBtn[i]), &rgba);
    }
    su.updating = false;
}

static gboolean monoFilter(const PangoFontFamily *family, const PangoFontFace *, gpointer) {
    return pango_font_family_is_monospace((PangoFontFamily *)family);
}

static void chooseFont(bool code) {
    GtkWidget *fd = gtk_font_chooser_dialog_new(code ? "Code font" : "Body font", GTK_WINDOW(su.dlg));
    std::string cur = (code ? g.monoFace : g.bodyFace) + " " + std::to_string(code ? g.prefs.codePt : g.prefs.bodyPt);
    gtk_font_chooser_set_font(GTK_FONT_CHOOSER(fd), cur.c_str());
    if (code) gtk_font_chooser_set_filter_func(GTK_FONT_CHOOSER(fd), monoFilter, NULL, NULL);
    if (gtk_dialog_run(GTK_DIALOG(fd)) == GTK_RESPONSE_OK) {
        PangoFontDescription *d = gtk_font_chooser_get_font_desc(GTK_FONT_CHOOSER(fd));
        if (d) {
            const char *fam = pango_font_description_get_family(d);
            std::string family = fam ? fam : "";
            size_t comma = family.find(',');
            if (comma != std::string::npos) family = family.substr(0, comma);
            double sz = (double)pango_font_description_get_size(d) / PANGO_SCALE;
            if (pango_font_description_get_size_is_absolute(d)) sz = sz * 72.0 / 96.0;
            int pt = clampInt((int)std::lround(sz), 6, 72);
            if (!family.empty()) {
                if (code) {
                    g.prefs.codeFace = family;
                    g.prefs.codePt = pt;
                } else {
                    g.prefs.bodyFace = family;
                    g.prefs.bodyPt = pt;
                }
            }
            pango_font_description_free(d);
        }
    }
    gtk_widget_destroy(fd);
    applyPrefs(true);
    refreshSettingsControls();
}

static void onBodyFont(GtkButton *, gpointer) { chooseFont(false); }
static void onCodeFont(GtkButton *, gpointer) { chooseFont(true); }

static void onThemeRadio(GtkToggleButton *, gpointer) {
    if (su.updating) return;
    g.prefs.dark = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(su.darkRadio));
    applyPrefs(true);
    refreshSettingsControls();
}

static void onColorSet(GtkColorButton *btn, gpointer data) {
    if (su.updating) return;
    int idx = GPOINTER_TO_INT(data);
    GdkRGBA c;
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(btn), &c);
    Color v = ((Color)std::lround(c.red * 255) << 16) | ((Color)std::lround(c.green * 255) << 8) | (Color)std::lround(c.blue * 255);
    int which = g.prefs.dark ? 0 : 1;
    g.prefs.hasColor[which][idx] = true;
    g.prefs.color[which][idx] = v;
    applyPrefs(true);
    refreshSettingsControls();
}

static void onNarrowToggle(GtkToggleButton *, gpointer) {
    if (su.updating) return;
    g.prefs.narrow = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(su.narrowCheck));
    applyPrefs(true);
    refreshSettingsControls();
}

static void onWidthChanged(GtkSpinButton *s, gpointer) {
    if (su.updating) return;
    g.prefs.narrowWidth = clampInt(gtk_spin_button_get_value_as_int(s), 300, 3000);
    if (g.prefs.narrow) applyPrefs(true);
}

static GtkWidget *makeFrame(const char *title, GtkWidget *box) {
    GtkWidget *f = gtk_frame_new(title);
    gtk_container_set_border_width(GTK_CONTAINER(box), 8);
    gtk_container_add(GTK_CONTAINER(f), box);
    return f;
}

static void openSettings() {
    if (su.dlg) return;
    Prefs original = g.prefs;
    su.dlg = gtk_dialog_new_with_buttons("Settings", GTK_WINDOW(g.win), (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                         NULL, NULL);
    gtk_dialog_add_button(GTK_DIALOG(su.dlg), "Restore Defaults", RESP_RESTORE);
    gtk_dialog_add_button(GTK_DIALOG(su.dlg), "Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(su.dlg), "OK", GTK_RESPONSE_OK);
    gtk_dialog_set_default_response(GTK_DIALOG(su.dlg), GTK_RESPONSE_OK);
    gtk_window_set_resizable(GTK_WINDOW(su.dlg), FALSE);
    su.updating = true;

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(su.dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    // Theme
    GtkWidget *tbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    su.darkRadio = gtk_radio_button_new_with_label(NULL, "Dark");
    su.lightRadio = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(su.darkRadio), "Light");
    gtk_box_pack_start(GTK_BOX(tbox), su.darkRadio, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tbox), su.lightRadio, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), makeFrame("Theme", tbox), FALSE, FALSE, 0);
    g_signal_connect(su.darkRadio, "toggled", G_CALLBACK(onThemeRadio), NULL);

    // Fonts
    GtkWidget *fgrid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(fgrid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(fgrid), 10);
    su.bodyLabel = gtk_label_new("");
    su.codeLabel = gtk_label_new("");
    gtk_widget_set_halign(su.bodyLabel, GTK_ALIGN_START);
    gtk_widget_set_halign(su.codeLabel, GTK_ALIGN_START);
    gtk_widget_set_hexpand(su.bodyLabel, TRUE);
    GtkWidget *bb = gtk_button_new_with_label("Change...");
    GtkWidget *cb = gtk_button_new_with_label("Change...");
    GtkWidget *l1 = gtk_label_new("Body text:");
    GtkWidget *l2 = gtk_label_new("Code:");
    gtk_widget_set_halign(l1, GTK_ALIGN_START);
    gtk_widget_set_halign(l2, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(fgrid), l1, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(fgrid), su.bodyLabel, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(fgrid), bb, 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(fgrid), l2, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(fgrid), su.codeLabel, 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(fgrid), cb, 2, 1, 1, 1);
    gtk_box_pack_start(GTK_BOX(content), makeFrame("Fonts", fgrid), FALSE, FALSE, 0);
    g_signal_connect(bb, "clicked", G_CALLBACK(onBodyFont), NULL);
    g_signal_connect(cb, "clicked", G_CALLBACK(onCodeFont), NULL);

    // Colors (two columns x five rows)
    GtkWidget *cgrid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(cgrid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(cgrid), 10);
    for (int i = 0; i < NCOLORS; i++) {
        int col = i / 5, row = i % 5;
        GtkWidget *lab = gtk_label_new(kColorLabels[i]);
        gtk_widget_set_halign(lab, GTK_ALIGN_START);
        gtk_widget_set_hexpand(lab, TRUE);
        su.colorBtn[i] = gtk_color_button_new();
        gtk_grid_attach(GTK_GRID(cgrid), lab, col * 2, row, 1, 1);
        gtk_grid_attach(GTK_GRID(cgrid), su.colorBtn[i], col * 2 + 1, row, 1, 1);
        g_signal_connect(su.colorBtn[i], "color-set", G_CALLBACK(onColorSet), GINT_TO_POINTER(i));
    }
    su.colorFrame = makeFrame("Colors", cgrid);
    gtk_box_pack_start(GTK_BOX(content), su.colorFrame, FALSE, FALSE, 0);

    // Reading column
    GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    su.narrowCheck = gtk_check_button_new_with_label("Narrow reading column");
    su.widthSpin = gtk_spin_button_new_with_range(300, 3000, 10);
    gtk_box_pack_start(GTK_BOX(rbox), su.narrowCheck, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rbox), gtk_label_new("Width:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rbox), su.widthSpin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(rbox), gtk_label_new("pixels"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), makeFrame("Reading column", rbox), FALSE, FALSE, 0);
    g_signal_connect(su.narrowCheck, "toggled", G_CALLBACK(onNarrowToggle), NULL);
    g_signal_connect(su.widthSpin, "value-changed", G_CALLBACK(onWidthChanged), NULL);

    gtk_widget_show_all(su.dlg);
    su.updating = false;
    refreshSettingsControls();

    for (;;) {
        int r = gtk_dialog_run(GTK_DIALOG(su.dlg));
        if (r == RESP_RESTORE) {
            g.prefs = Prefs();
            applyPrefs(true);
            refreshSettingsControls();
            continue;
        }
        if (r == GTK_RESPONSE_OK) {
            savePrefs();
        } else {
            g.prefs = original;
            applyPrefs(true);
        }
        break;
    }
    gtk_widget_destroy(su.dlg);
    su.dlg = NULL;
    gtk_widget_grab_focus(g.area);
}

// ----------------------------------------------------------------- menus ---

static void onMenuActivate(GtkMenuItem *, gpointer data);

static GtkWidget *addItem(GtkWidget *menu, const char *label, const char *accel, int id, bool check = false) {
    GtkWidget *item = check ? gtk_check_menu_item_new() : gtk_menu_item_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    GtkWidget *l = gtk_label_new_with_mnemonic(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
    if (accel && *accel) {
        GtkWidget *a = gtk_label_new(accel);
        gtk_widget_set_sensitive(a, FALSE);  // dimmed, like a real accelerator
        gtk_box_pack_end(GTK_BOX(box), a, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(item), box);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    g_signal_connect(item, "activate", G_CALLBACK(onMenuActivate), GINT_TO_POINTER(id));
    g.items[id] = item;
    return item;
}

static void addSep(GtkWidget *menu) { gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new()); }

static GtkWidget *addMenu(GtkWidget *bar, const char *title) {
    GtkWidget *top = gtk_menu_item_new_with_mnemonic(title);
    GtkWidget *menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), top);
    return menu;
}

static GtkWidget *buildMenu() {
    GtkWidget *bar = gtk_menu_bar_new();
    GtkWidget *file = addMenu(bar, "_File");
    addItem(file, "_Open...", "Ctrl+O", IDM_OPEN);
    addItem(file, "_Reload", "F5", IDM_RELOAD);
    addItem(file, "_Close", "Ctrl+W", IDM_CLOSE);
    addSep(file);
    addItem(file, "_Back", "Alt+Left", IDM_BACK);
    addItem(file, "_Forward", "Alt+Right", IDM_FORWARD);
    addSep(file);
    addItem(file, "E_xit", "Ctrl+Q", IDM_EXIT);

    GtkWidget *edit = addMenu(bar, "_Edit");
    addItem(edit, "_Copy", "Ctrl+C", IDM_COPY);
    addItem(edit, "Select _All", "Ctrl+A", IDM_SELALL);
    addSep(edit);
    addItem(edit, "_Find...", "Ctrl+F", IDM_FIND);
    addItem(edit, "Find _Next", "F3", IDM_FINDNEXT);
    addItem(edit, "Find _Previous", "Shift+F3", IDM_FINDPREV);

    GtkWidget *view = addMenu(bar, "_View");
    addItem(view, "Zoom _In", "Ctrl++", IDM_ZOOMIN);
    addItem(view, "Zoom _Out", "Ctrl+-", IDM_ZOOMOUT);
    addItem(view, "_Actual Size", "Ctrl+0", IDM_ZOOMRESET);
    addSep(view);
    addItem(view, "_Dark Theme", "Ctrl+T", IDM_THEME, true);
    addItem(view, "_Narrow Reading Column", "Ctrl+N", IDM_NARROW, true);
    addItem(view, "_Full Screen", "F11", IDM_FULLSCREEN, true);

    GtkWidget *settings = addMenu(bar, "_Settings");
    addItem(settings, "_Preferences...", "Ctrl+,", IDM_SETTINGS);

    GtkWidget *help = addMenu(bar, "_Help");
    addItem(help, "_About GhostReader", "", IDM_ABOUT);
    return bar;
}

static void runCommand(int id) {
    switch (id) {
        case IDM_OPEN: openDialog(); break;
        case IDM_RELOAD:
            if (!g.path.empty()) loadFile(g.path, true, false);
            break;
        case IDM_CLOSE: closeDocument(); break;
        case IDM_BACK: goBack(); break;
        case IDM_FORWARD: goForward(); break;
        case IDM_EXIT: gtk_widget_destroy(g.win); break;
        case IDM_COPY: copySelection(); break;
        case IDM_SELALL: selectAll(); break;
        case IDM_FIND: openFind(); break;
        case IDM_FINDNEXT:
            if (g.matches.empty()) openFind();
            else gotoMatch(g.curMatch + 1);
            break;
        case IDM_FINDPREV:
            if (g.matches.empty()) openFind();
            else gotoMatch(g.curMatch - 1);
            break;
        case IDM_ZOOMIN: setZoom(g.zoom * 1.1); break;
        case IDM_ZOOMOUT: setZoom(g.zoom / 1.1); break;
        case IDM_ZOOMRESET: setZoom(1.0); break;
        case IDM_THEME: toggleTheme(); break;
        case IDM_NARROW: toggleNarrow(); break;
        case IDM_SETTINGS: openSettings(); break;
        case IDM_FULLSCREEN: toggleFullscreen(); break;
        case IDM_ABOUT: showAbout(); break;
    }
}

static void onMenuActivate(GtkMenuItem *, gpointer data) {
    if (g.syncingMenu) return;
    int id = GPOINTER_TO_INT(data);
    runCommand(id);
    if (id == IDM_EXIT || !g.win) return;  // the window (and its menu) is already gone
    updateMenuChecks();  // a clicked check item flips itself; put it back in line with the real state
}

// ---------------------------------------------------------------- painting -

static void paintScrollbars(cairo_t *cr) {
    IRect track, thumb;
    int s = g.scale;
    if (vBar(track, thumb))
        fillRoundRect(cr, thumb.left + 2 * s, thumb.top, thumb.right - 1 * s, thumb.bottom, 3.0 * s,
                      (g.hoverV || g.dragV) ? g.theme.scrollThumbHover : g.theme.scrollThumb);
    if (hBar(track, thumb))
        fillRoundRect(cr, thumb.left, thumb.top + 2 * s, thumb.right, thumb.bottom - 1 * s, 3.0 * s,
                      (g.hoverH || g.dragH) ? g.theme.scrollThumbHover : g.theme.scrollThumb);
}

static gboolean onDraw(GtkWidget *, cairo_t *cr, gpointer) {
    int s = g.scale;
    if (s > 1) cairo_scale(cr, 1.0 / s, 1.0 / s);  // we draw in device pixels
    PaintState st;
    st.layout = &g.layout;
    st.meas = &g.meas;
    st.theme = &g.theme;
    st.dark = g.dark;
    st.scrollX = g.scrollX;
    st.scrollY = g.scrollY;
    st.hasSel = g.hasSel;
    st.selA = g.selA;
    st.selB = g.selB;
    st.findOpen = g.findOpen;
    st.matches = &g.matches;
    st.curMatch = g.curMatch;
    paintPage(cr, g.clientW, g.clientH, st, drawImage);
    paintScrollbars(cr);
    return TRUE;
}

static void onSizeAllocate(GtkWidget *w, GdkRectangle *a, gpointer) {
    g.scale = std::max(1, gtk_widget_get_scale_factor(w));
    g.clientW = a->width * g.scale;
    g.clientH = a->height * g.scale;
    layoutFindBox();
    relayoutKeepPosition();
}

static void onScaleChanged(GObject *w, GParamSpec *, gpointer) {
    int s = std::max(1, gtk_widget_get_scale_factor(GTK_WIDGET(w)));
    if (s == g.scale) return;
    GdkScreen *scr = gtk_widget_get_screen(GTK_WIDGET(w));
    double res = scr ? gdk_screen_get_resolution(scr) : -1;
    g.scale = s;
    g.dpi = (int)std::lround((res > 0 ? res : 96.0) * s);
    GtkAllocation a;
    gtk_widget_get_allocation(GTK_WIDGET(w), &a);
    g.clientW = a.width * s;
    g.clientH = a.height * s;
    clearImages();
    relayoutKeepPosition();
}

// ------------------------------------------------------------ mouse / keys -

static void docPoint(int cx, int cy, int &dx, int &dy) {
    dx = cx + g.scrollX;
    dy = cy + g.scrollY;
}

static void updateDragSelection(int cx, int cy) {
    int dx, dy;
    docPoint(cx, cy, dx, dy);
    TextPos p;
    if (hitText(g.layout, g.meas, dx, dy, p)) {
        g.selB = p;
        g.hasSel = true;
        redraw();
    }
}

static void setCursorKind(int kind) {
    if (kind == g.cursorKind) return;
    if (!g.area) return;
    g.cursorKind = kind;
    GdkWindow *w = gtk_widget_get_window(g.area);
    if (!w) return;
    const char *names[] = {"default", "pointer", "text"};
    GdkCursor *c = gdk_cursor_new_from_name(gdk_window_get_display(w), names[kind]);
    gdk_window_set_cursor(w, c);
    if (c) g_object_unref(c);
}

static void updateCursor(int x, int y) {
    IRect t, th;
    if ((vBar(t, th) && ptIn(t, x, y)) || (hBar(t, th) && ptIn(t, x, y))) return setCursorKind(0);
    int dx, dy;
    docPoint(x, y, dx, dy);
    if (linkAt(g.layout, dx, dy) >= 0) return setCursorKind(1);
    for (size_t i = 0; i < g.layout.items.size(); i++) {
        const Item &it = g.layout.items[i];
        if (it.kind == IK_TEXT && it.selectable && dx >= it.x && dx < it.x + it.w && dy >= it.y && dy < it.y + it.h)
            return setCursorKind(2);
    }
    setCursorKind(0);
}

static gboolean autoscrollTick(gpointer) {
    if (!g.dragging) {
        g.autoscrollId = 0;
        return FALSE;
    }
    int dy = 0;
    if (g.lastY < 0) dy = std::max(-lineStep(), g.lastY);
    else if (g.lastY > g.clientH) dy = std::min(lineStep(), g.lastY - g.clientH);
    if (dy != 0) {
        scrollBy(0, dy);
        if (g.moved) updateDragSelection(g.lastX, g.lastY);
    }
    return TRUE;
}

static void stopAutoscroll() {
    if (g.autoscrollId) {
        g_source_remove(g.autoscrollId);
        g.autoscrollId = 0;
    }
}

static void onPress(int x, int y, int clicks) {
    gtk_widget_grab_focus(g.area);
    IRect t, th;
    if (vBar(t, th) && ptIn(t, x, y)) {
        if (ptIn(th, x, y)) {
            g.dragV = true;
            g.dragOffset = y - th.top;
        } else {
            scrollBy(0, y < th.top ? -(g.clientH - 40) : (g.clientH - 40));
        }
        redraw();
        return;
    }
    if (hBar(t, th) && ptIn(t, x, y)) {
        if (ptIn(th, x, y)) {
            g.dragH = true;
            g.dragOffset = x - th.left;
        } else {
            scrollBy(x < th.left ? -(g.clientW - 40) : (g.clientW - 40), 0);
        }
        redraw();
        return;
    }
    int dx, dy;
    docPoint(x, y, dx, dy);
    TextPos p;
    if (!hitText(g.layout, g.meas, dx, dy, p)) {
        clearSelection();
        redraw();
        return;
    }
    if (clicks >= 2) {  // double click = word, triple click = paragraph
        g.dragging = false;
        stopAutoscroll();
        TextPos a, b;
        if (clicks == 2) wordAt(g.layout, p, a, b);
        else blockAt(g.layout, p, a, b);
        g.selA = a;
        g.selB = b;
        g.hasSel = !(a == b);
        redraw();
        return;
    }
    g.selA = g.selB = p;
    g.hasSel = false;
    g.dragging = true;
    g.moved = false;
    g.downX = x;
    g.downY = y;
    if (!g.autoscrollId) g.autoscrollId = g_timeout_add(40, autoscrollTick, NULL);
    redraw();
}

static gboolean onButtonPress(GtkWidget *, GdkEventButton *e, gpointer) {
    int x = (int)(e->x * g.scale), y = (int)(e->y * g.scale);
    g.lastX = x;
    g.lastY = y;
    if (e->button == 1) {
        int clicks = e->type == GDK_3BUTTON_PRESS ? 3 : (e->type == GDK_2BUTTON_PRESS ? 2 : 1);
        onPress(x, y, clicks);
    } else if (e->button == 8) {
        goBack();
    } else if (e->button == 9) {
        goForward();
    }
    return TRUE;
}

static gboolean onButtonRelease(GtkWidget *, GdkEventButton *e, gpointer) {
    if (e->button != 1) return TRUE;
    int x = (int)(e->x * g.scale), y = (int)(e->y * g.scale);
    bool wasDrag = g.dragging;
    g.dragV = g.dragH = false;
    g.dragging = false;
    stopAutoscroll();
    if (wasDrag && !g.moved) {
        int dx, dy;
        docPoint(x, y, dx, dy);
        int lk = linkAt(g.layout, dx, dy);
        clearSelection();
        redraw();
        if (lk >= 0) activateLink(g.layout.links[lk]);
    }
    redraw();
    return TRUE;
}

static gboolean onMotion(GtkWidget *, GdkEventMotion *e, gpointer) {
    int x = (int)(e->x * g.scale), y = (int)(e->y * g.scale);
    g.lastX = x;
    g.lastY = y;
    IRect t, th;
    bool hv = vBar(t, th) && ptIn(t, x, y);
    bool hh = hBar(t, th) && ptIn(t, x, y);
    if (hv != g.hoverV || hh != g.hoverH) {
        g.hoverV = hv;
        g.hoverH = hh;
        redraw();
    }
    if (g.dragV && vBar(t, th)) {
        int len = (t.bottom - t.top) - (th.bottom - th.top);
        if (len > 0) {
            int pos = std::min(std::max(0, y - g.dragOffset - t.top), len);
            setScroll(g.scrollX, (int)((double)pos / len * maxScrollY()));
        }
        return TRUE;
    }
    if (g.dragH && hBar(t, th)) {
        int len = (t.right - t.left) - (th.right - th.left);
        if (len > 0) {
            int pos = std::min(std::max(0, x - g.dragOffset - t.left), len);
            setScroll((int)((double)pos / len * maxScrollX()), g.scrollY);
        }
        return TRUE;
    }
    if (g.dragging) {
        if (std::abs(x - g.downX) > 3 || std::abs(y - g.downY) > 3) g.moved = true;
        if (g.moved) updateDragSelection(x, y);
    } else {
        updateCursor(x, y);
    }
    return TRUE;
}

static gboolean onLeave(GtkWidget *, GdkEventCrossing *, gpointer) {
    if (g.hoverV || g.hoverH) {
        g.hoverV = g.hoverH = false;
        redraw();
    }
    return FALSE;
}

static gboolean onScroll(GtkWidget *, GdkEventScroll *e, gpointer) {
    double dx = 0, dy = 0;
    switch (e->direction) {
        case GDK_SCROLL_UP: dy = -1; break;
        case GDK_SCROLL_DOWN: dy = 1; break;
        case GDK_SCROLL_LEFT: dx = -1; break;
        case GDK_SCROLL_RIGHT: dx = 1; break;
        case GDK_SCROLL_SMOOTH:
            dx = e->delta_x;
            dy = e->delta_y;
            break;
        default: break;
    }
    bool ctrl = (e->state & GDK_CONTROL_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
    if (ctrl) {
        g.zoomAccum += -dy;
        while (g.zoomAccum >= 1.0) {
            setZoom(g.zoom * 1.1);
            g.zoomAccum -= 1.0;
        }
        while (g.zoomAccum <= -1.0) {
            setZoom(g.zoom / 1.1);
            g.zoomAccum += 1.0;
        }
    } else if (shift) {
        scrollBy((int)std::lround(dy * lineStep() * 3), 0);
    } else {
        scrollBy((int)std::lround(dx * lineStep() * 3), (int)std::lround(dy * lineStep() * 2));
    }
    return TRUE;
}

static gboolean onKeyPress(GtkWidget *, GdkEventKey *e, gpointer) {
    guint k = e->keyval;
    bool ctrl = (e->state & GDK_CONTROL_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0, alt = (e->state & GDK_MOD1_MASK) != 0;
    bool inFind = g.findOpen && g.entry && gtk_widget_has_focus(g.entry);
    if (inFind) {  // the find box keeps its own keys (Ctrl+C etc.)
        if (k == GDK_KEY_Return || k == GDK_KEY_KP_Enter || k == GDK_KEY_F3) {
            gotoMatch(g.curMatch + (shift ? -1 : 1));
            return TRUE;
        }
        if (k == GDK_KEY_Escape) {
            closeFind();
            return TRUE;
        }
        if (ctrl && (k == GDK_KEY_f || k == GDK_KEY_F)) {
            openFind();
            return TRUE;
        }
        return FALSE;
    }
    if (ctrl && !alt) {
        switch (gdk_keyval_to_lower(k)) {
            case GDK_KEY_o: runCommand(IDM_OPEN); return TRUE;
            case GDK_KEY_r: runCommand(IDM_RELOAD); return TRUE;
            case GDK_KEY_w: runCommand(IDM_CLOSE); return TRUE;
            case GDK_KEY_q: runCommand(IDM_EXIT); return TRUE;
            case GDK_KEY_c: runCommand(IDM_COPY); return TRUE;
            case GDK_KEY_a: runCommand(IDM_SELALL); return TRUE;
            case GDK_KEY_f: runCommand(IDM_FIND); return TRUE;
            case GDK_KEY_t: runCommand(IDM_THEME); return TRUE;
            case GDK_KEY_n: runCommand(IDM_NARROW); return TRUE;
            case GDK_KEY_comma: runCommand(IDM_SETTINGS); return TRUE;
            case GDK_KEY_plus:
            case GDK_KEY_equal:
            case GDK_KEY_KP_Add: runCommand(IDM_ZOOMIN); return TRUE;
            case GDK_KEY_minus:
            case GDK_KEY_KP_Subtract: runCommand(IDM_ZOOMOUT); return TRUE;
            case GDK_KEY_0:
            case GDK_KEY_KP_0: runCommand(IDM_ZOOMRESET); return TRUE;
            case GDK_KEY_F4: runCommand(IDM_CLOSE); return TRUE;
            default: break;
        }
    }
    if (alt) {
        if (k == GDK_KEY_Left) { goBack(); return TRUE; }
        if (k == GDK_KEY_Right) { goForward(); return TRUE; }
        return FALSE;
    }
    switch (k) {
        case GDK_KEY_F5: runCommand(IDM_RELOAD); return TRUE;
        case GDK_KEY_F3:
            runCommand(shift ? IDM_FINDPREV : IDM_FINDNEXT);
            return TRUE;
        case GDK_KEY_F11: runCommand(IDM_FULLSCREEN); return TRUE;
        case GDK_KEY_Up: scrollBy(0, -lineStep()); return TRUE;
        case GDK_KEY_Down: scrollBy(0, lineStep()); return TRUE;
        case GDK_KEY_Left: scrollBy(-lineStep(), 0); return TRUE;
        case GDK_KEY_Right: scrollBy(lineStep(), 0); return TRUE;
        case GDK_KEY_Page_Up: scrollBy(0, -(g.clientH - lineStep())); return TRUE;
        case GDK_KEY_Page_Down: scrollBy(0, g.clientH - lineStep()); return TRUE;
        case GDK_KEY_space: scrollBy(0, (shift ? -1 : 1) * (g.clientH - lineStep())); return TRUE;
        case GDK_KEY_Home: setScroll(g.scrollX, 0); return TRUE;
        case GDK_KEY_End: setScroll(g.scrollX, maxScrollY()); return TRUE;
        case GDK_KEY_BackSpace: goBack(); return TRUE;
        case GDK_KEY_Escape:
            if (g.findOpen) closeFind();
            else if (g.fullscreen) toggleFullscreen();
            else if (g.hasSel) {
                clearSelection();
                redraw();
            }
            return TRUE;
        default: break;
    }
    return FALSE;
}

static gboolean watchTick(gpointer) {
    if (!g.path.empty() && !g.dragging) {
        struct timespec ts;
        off_t sz;
        if (getFileStamp(g.path, ts, sz) &&
            (ts.tv_sec != g.lastWrite.tv_sec || ts.tv_nsec != g.lastWrite.tv_nsec || sz != g.lastSize)) {
            std::string src;
            if (readWholeFile(g.path, src)) showText(src, g.path, true);
        }
    }
    return TRUE;
}

static void onDragData(GtkWidget *, GdkDragContext *ctx, gint, gint, GtkSelectionData *data, guint, guint time, gpointer) {
    std::string file;
    gchar **uris = gtk_selection_data_get_uris(data);
    if (uris && uris[0]) {
        gchar *f = g_filename_from_uri(uris[0], NULL, NULL);
        if (f) file = f;
        g_free(f);
    }
    g_strfreev(uris);
    if (file.empty()) {  // some programs drop the path as plain text
        guchar *t = gtk_selection_data_get_text(data);
        if (t) {
            std::string line = (const char *)t;
            g_free(t);
            size_t nl = line.find_first_of("\r\n");
            if (nl != std::string::npos) line = line.substr(0, nl);
            if (startsWithNoCase(line, "file://")) {
                gchar *f = g_filename_from_uri(line.c_str(), NULL, NULL);
                if (f) file = f;
                g_free(f);
            } else if (!line.empty() && line[0] == '/') {
                file = line;
            }
        }
    }
    bool ok = !file.empty() && loadFile(file, false, true);
    gtk_drag_finish(ctx, ok, FALSE, time);  // never delete the original
}

static gboolean onConfigure(GtkWidget *w, GdkEventConfigure *, gpointer) {
    if (!g.maximized && !g.fullscreen) {
        gtk_window_get_position(GTK_WINDOW(w), &g.normX, &g.normY);
        gtk_window_get_size(GTK_WINDOW(w), &g.normW, &g.normH);
    }
    return FALSE;
}

static gboolean onWindowState(GtkWidget *, GdkEventWindowState *e, gpointer) {
    if (e->changed_mask & GDK_WINDOW_STATE_MAXIMIZED) g.maximized = (e->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
    if (e->changed_mask & GDK_WINDOW_STATE_FULLSCREEN) {
        g.fullscreen = (e->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
        if (g.menubar) gtk_widget_set_visible(g.menubar, !g.fullscreen);  // like the Windows version: no menu in full screen
        updateMenuChecks();
    }
    return FALSE;
}

static void onDestroy(GtkWidget *, gpointer) {
    savePrefs();
    stopAutoscroll();
    clearImages();
    if (g.doc) {
        cmark_node_free(g.doc);
        g.doc = NULL;
    }
    // The widgets are being destroyed: forget them so nothing touches them afterwards.
    g.items.clear();
    g.win = g.area = g.entry = g.menubar = NULL;
    gtk_main_quit();
}

// -------------------------------------------------------------------- main -

// If the program ever crashes, print where (so it can be looked up with addr2line) instead of
// just "Segmentation fault".
static void crashHandler(int sig) {
    const char msg[] = "\nGhostReader crashed.  Backtrace (look up the +0x offsets with: addr2line -f -C -e ./GhostReader):\n";
    ssize_t ignored = write(2, msg, sizeof msg - 1);
    (void)ignored;
    void *frames[64];
    int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void installCrashHandler() {
    static char altStack[64 * 1024];  // so the report still works after a stack overflow
    stack_t ss;
    ss.ss_sp = altStack;
    ss.ss_size = sizeof altStack;
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = crashHandler;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    void *warm[2];
    backtrace(warm, 2);  // load the backtrace support now, not in the middle of a crash
}

int main(int argc, char **argv) {
    // --reset forgets every saved setting (no window needed).
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--reset") == 0) {
            std::string p = configPath();
            int r = g_remove(p.c_str());
            std::printf(r == 0 || !g_file_test(p.c_str(), G_FILE_TEST_EXISTS)
                            ? "All GhostReader settings were removed (%s).\n"
                            : "Could not remove %s\n",
                        p.c_str());
            return 0;
        }
    }

    installCrashHandler();
    installEmbeddedFonts();  // before GTK starts, so its font system sees them from the beginning
    gtk_init(&argc, &argv);
    cmark_gfm_core_extensions_ensure_registered();

    std::string startFile;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-' && startFile.empty()) startFile = argv[i];

    GKeyFile *kf = g_key_file_new();
    bool haveConf = g_key_file_load_from_file(kf, configPath().c_str(), G_KEY_FILE_NONE, NULL) != FALSE;
    loadPrefs(kf);  // defaults for anything missing
    int winW = clampInt(kfInt(kf, "WinW", 1000), 300, 10000), winH = clampInt(kfInt(kf, "WinH", 800), 200, 10000);
    int winX = kfInt(kf, "WinX", -1), winY = kfInt(kf, "WinY", -1);
    bool wasMax = kfInt(kf, "Maximized", 0) != 0;
    bool haveBounds = haveConf && g_key_file_has_key(kf, kGroup, "WinX", NULL) && !(winX == -1 && winY == -1);
    g_key_file_free(kf);
    g.normW = winW;
    g.normH = winH;

    GdkScreen *scr = gdk_screen_get_default();
    double res = scr ? gdk_screen_get_resolution(scr) : -1;
    g.dpi = (int)std::lround(res > 0 ? res : 96.0);
    if (g.dpi < 72) g.dpi = 96;

    g.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(g.win), winW, winH);
    if (haveBounds) gtk_window_move(GTK_WINDOW(g.win), winX, winY);
    if (wasMax) gtk_window_maximize(GTK_WINDOW(g.win));
    gtk_window_set_title(GTK_WINDOW(g.win), kAppName);
    {  // the icon is built into the program (no files needed next to it)
        size_t n = 0;
        const unsigned char *png = embeddedIconPng(&n);
        GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
        if (gdk_pixbuf_loader_write(loader, png, n, NULL) && gdk_pixbuf_loader_close(loader, NULL)) {
            GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader);  // owned by the loader
            if (pb) gtk_window_set_icon(GTK_WINDOW(g.win), pb);
        }
        g_object_unref(loader);
        gtk_window_set_default_icon_name("GhostReader");  // used when installed (make install)
    }

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g.menubar = buildMenu();
    gtk_box_pack_start(GTK_BOX(vbox), g.menubar, FALSE, FALSE, 0);

    GtkWidget *overlay = gtk_overlay_new();
    g.area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(g.area, TRUE);
    gtk_widget_add_events(g.area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                      GDK_LEAVE_NOTIFY_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    gtk_container_add(GTK_CONTAINER(overlay), g.area);
    g.entry = gtk_entry_new();
    gtk_widget_set_no_show_all(g.entry, TRUE);
    gtk_widget_set_halign(g.entry, GTK_ALIGN_END);
    gtk_widget_set_valign(g.entry, GTK_ALIGN_START);
    gtk_widget_set_margin_end(g.entry, kScrollBarW + 8);
    gtk_widget_set_margin_top(g.entry, 6);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), g.entry);
    gtk_box_pack_start(GTK_BOX(vbox), overlay, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(g.win), vbox);

    g.meas.imageHook = imageInfo;
    g.scale = std::max(1, gtk_widget_get_scale_factor(g.win));
    applyPrefs(false);

    g_signal_connect(g.area, "draw", G_CALLBACK(onDraw), NULL);
    g_signal_connect(g.area, "size-allocate", G_CALLBACK(onSizeAllocate), NULL);
    g_signal_connect(g.area, "notify::scale-factor", G_CALLBACK(onScaleChanged), NULL);
    g_signal_connect(g.area, "button-press-event", G_CALLBACK(onButtonPress), NULL);
    g_signal_connect(g.area, "button-release-event", G_CALLBACK(onButtonRelease), NULL);
    g_signal_connect(g.area, "motion-notify-event", G_CALLBACK(onMotion), NULL);
    g_signal_connect(g.area, "leave-notify-event", G_CALLBACK(onLeave), NULL);
    g_signal_connect(g.area, "scroll-event", G_CALLBACK(onScroll), NULL);
    g_signal_connect(g.entry, "changed", G_CALLBACK(onEntryChanged), NULL);
    g_signal_connect(g.win, "key-press-event", G_CALLBACK(onKeyPress), NULL);
    g_signal_connect(g.win, "configure-event", G_CALLBACK(onConfigure), NULL);
    g_signal_connect(g.win, "window-state-event", G_CALLBACK(onWindowState), NULL);
    g_signal_connect(g.win, "destroy", G_CALLBACK(onDestroy), NULL);

    // Dropping a file anywhere on the window opens it.  Accept every action a file manager might
    // propose (copy, move or link): we only read the file, we never change or delete it.
    gtk_drag_dest_set(g.win, GTK_DEST_DEFAULT_ALL, NULL, 0, (GdkDragAction)(GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK));
    gtk_drag_dest_add_uri_targets(g.win);
    gtk_drag_dest_add_text_targets(g.win);
    g_signal_connect(g.win, "drag-data-received", G_CALLBACK(onDragData), NULL);

    updateMenuState();
    updateMenuChecks();

    bool loaded = false;
    if (!startFile.empty()) loaded = loadFile(startFile, false, false);
    if (!loaded) showText(kWelcome, "", false);

    gtk_widget_show_all(g.win);
    gtk_widget_grab_focus(g.area);
    if (!startFile.empty() && !loaded) messageBox(GTK_MESSAGE_ERROR, "Could not read:\n" + startFile);

    g_timeout_add(1000, watchTick, NULL);
    gtk_main();
    return 0;
}
