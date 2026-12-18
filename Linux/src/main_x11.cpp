// main_x11.cpp - GhostReader for Linux, with NO library dependencies.
//
// A read-only Markdown viewer.  The window is a plain X11 connection spoken directly over the
// socket (x11.cpp), the page, the menus and the dialogs are drawn by our own code, fonts are
// rasterized by our own TrueType code and pictures are decoded by our own decoders.  The result is
// one static executable that runs on any Linux with an X server (or XWayland).
//
// All settings live in ONE file:  ~/.config/GhostReader/settings.conf

#include <dirent.h>
#include <strings.h>
#include <cctype>
#include <execinfo.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "cmark-gfm-core-extensions.h"
#include "cmark-gfm.h"
#include "embedded_icon.h"
#include "imgdecode.h"
#include "layout.h"
#include "soft_render.h"
#include "soft_text.h"
#include "ui.h"
#include "x11.h"

using namespace mdr;
using ui::S;

static const char *kAppName = "GhostReader";
static const char *kVersion = "0.5.0";
static const int kScrollBarW = 10;

enum {
    IDM_OPEN = 100, IDM_RELOAD, IDM_CLOSE, IDM_BACK, IDM_FORWARD, IDM_EXIT, IDM_COPY, IDM_SELALL, IDM_FIND,
    IDM_FINDNEXT, IDM_FINDPREV, IDM_ZOOMIN, IDM_ZOOMOUT, IDM_ZOOMRESET, IDM_THEME, IDM_FULLSCREEN, IDM_NARROW,
    IDM_SETTINGS, IDM_ABOUT
};

enum { NCOLORS = 10 };

struct Prefs {
    bool dark = true;
    std::string bodyFace, codeFace;  // empty = the built-in default
    int bodyPt = 12, codePt = 12;
    bool narrow = false;
    int narrowWidth = 760;
    bool hasColor[2][NCOLORS];  // [0] = dark theme, [1] = light theme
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
    xw::Display disp;
    ui::TextField findField;
    bool findFocused = false;

    std::string path;
    struct timespec lastWrite = {0, 0};
    off_t lastSize = 0;

    cmark_node *doc = NULL;
    Layout layout;
    SoftMeasurer meas;

    bool dark = true;
    Theme theme = Theme::dark();
    Options opt;
    double zoom = 1.0;
    int dpi = 96;
    int fontPt = 12, codePt = 12;
    bool narrow = false;
    int narrowWidthPx = 760;
    std::string bodyFace, monoFace;

    int winW = 0, winH = 0;      // whole window
    int menuH = 0;               // height of the menu bar (0 in full screen)
    int clientW = 0, clientH = 0;  // the page area
    int scrollX = 0, scrollY = 0;

    Canvas win, page;

    bool hasSel = false;
    TextPos selA, selB;
    bool dragging = false, moved = false;
    int downX = 0, downY = 0, lastX = 0, lastY = 0;

    bool hoverV = false, hoverH = false, dragV = false, dragH = false;
    int dragOffset = 0;

    bool findOpen = false;
    std::wstring findText;
    std::vector<Match> matches;
    int curMatch = -1;

    std::vector<HistoryEntry> back, forward;

    bool fullscreen = false, maximized = false;
    int normW = 1000, normH = 800;
    double zoomAccum = 0;

    bool dirty = true, needApply = false, quit = false;
    int menuOpen = -1, menuSel = -1;
    int menuHover = -1;

    std::vector<std::unique_ptr<ui::Dialog> > dialogs;
    Prefs prefs;
};
static App g;

// ------------------------------------------------------------ utilities ----

static void redraw() { g.dirty = true; }

static int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static char lowerCh(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static std::string lowerCopy(std::string s) {
    for (size_t i = 0; i < s.size(); i++) s[i] = lowerCh(s[i]);
    return s;
}
static bool startsWithNoCase(const std::string &s, const char *prefix) {
    size_t n = std::strlen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++)
        if (lowerCh(s[i]) != lowerCh(prefix[i])) return false;
    return true;
}
static std::string dirOf(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? "" : p.substr(0, s + 1);
}
static std::string fileNameOf(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
static std::string extOf(const std::string &p) {
    std::string f = fileNameOf(p);
    size_t d = f.find_last_of('.');
    return d == std::string::npos ? "" : lowerCopy(f.substr(d));
}
static bool isHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static std::string percentDecode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && isHex(s[i + 1]) && isHex(s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            o.push_back((char)strtol(hex, NULL, 16));
            i += 2;
        } else {
            o.push_back(s[i]);
        }
    }
    return o;
}

// Makes a path absolute and removes "." and ".." (the file does not have to exist).
static std::string fullPathOf(const std::string &p) {
    std::string abs = p;
    if (abs.empty() || abs[0] != '/') {
        char cwd[4096];
        if (!getcwd(cwd, sizeof cwd)) cwd[0] = 0;
        abs = std::string(cwd) + "/" + abs;
    }
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= abs.size()) {
        size_t e = abs.find('/', i);
        if (e == std::string::npos) e = abs.size();
        std::string seg = abs.substr(i, e - i);
        if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        i = e + 1;
    }
    std::string r;
    for (size_t k = 0; k < parts.size(); k++) r += "/" + parts[k];
    return r.empty() ? "/" : r;
}

static bool pathExists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}
static bool isDirectory(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static std::string homeDir() {
    const char *h = getenv("HOME");
    return h && *h ? h : "/";
}

static std::string configDir() {
    const char *x = getenv("XDG_CONFIG_HOME");
    std::string base = x && *x ? x : homeDir() + "/.config";
    return base + "/GhostReader";
}
static std::string configPath() { return configDir() + "/settings.conf"; }

static void mkdirs(const std::string &dir) {
    for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0700);
}

// ----------------------------------------------------- dialogs (helpers) ----

static void pushDialog(std::unique_ptr<ui::Dialog> d) {
    g.findFocused = false;
    g.dialogs.push_back(std::move(d));
    redraw();
}

static void messageBox(const std::string &title, const std::string &text) { pushDialog(ui::makeMessage(title, text)); }

// --------------------------------------------------------------- settings ---

static const char *kColorKeys[NCOLORS] = {"Background", "Text",        "Headings",     "Links",  "Code",
                                          "BlockQuotes", "TableLines", "TableStripes", "Rules", "Selection"};
static const char *kColorLabels[NCOLORS] = {"Background", "Text",         "Headings",     "Links",
                                            "Code",       "Block quotes", "Table lines",  "Table stripes",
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

// A tiny INI reader: [group] headers and key=value lines (the same format the GTK version used).
typedef std::map<std::string, std::string> Ini;

static Ini readIni(const std::string &path) {
    Ini ini;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return ini;
    std::string data;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, n);
    fclose(f);
    bool inGroup = false;
    size_t i = 0;
    while (i < data.size()) {
        size_t e = data.find('\n', i);
        if (e == std::string::npos) e = data.size();
        std::string line = data.substr(i, e - i);
        i = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            inGroup = line == "[GhostReader]";
            continue;
        }
        size_t eq = line.find('=');
        if (!inGroup || eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        size_t s = 0;
        while (s < v.size() && v[s] == ' ') s++;
        ini[k] = v.substr(s);
    }
    return ini;
}
static int iniInt(const Ini &ini, const char *key, int def) {
    Ini::const_iterator it = ini.find(key);
    if (it == ini.end() || it->second.empty()) return def;
    char *end = NULL;
    long v = strtol(it->second.c_str(), &end, 10);
    return end && *end == 0 ? (int)v : def;
}
static std::string iniStr(const Ini &ini, const char *key) {
    Ini::const_iterator it = ini.find(key);
    return it == ini.end() ? "" : it->second;
}

static void loadPrefs(const Ini &ini) {
    Prefs &p = g.prefs;
    p = Prefs();
    p.dark = iniInt(ini, "DarkTheme", 1) != 0;
    p.bodyFace = iniStr(ini, "BodyFont");
    p.codeFace = iniStr(ini, "CodeFont");
    p.bodyPt = clampInt(iniInt(ini, "BodyPt", 12), 6, 72);
    p.codePt = clampInt(iniInt(ini, "CodePt", 12), 6, 72);
    p.narrow = iniInt(ini, "Narrow", 0) != 0;
    p.narrowWidth = clampInt(iniInt(ini, "NarrowWidth", 760), 300, 3000);
    for (int w = 0; w < 2; w++)
        for (int i = 0; i < NCOLORS; i++) {
            std::string s = iniStr(ini, colorKey(w, i).c_str());
            unsigned v = 0;
            if (!s.empty() && std::sscanf(s.c_str(), "#%x", &v) == 1) {
                p.hasColor[w][i] = true;
                p.color[w][i] = (Color)(v & 0xFFFFFF);
            }
        }
    g.zoom = clampInt(iniInt(ini, "Zoom", 100), 40, 400) / 100.0;
}

static void savePrefs() {
    const Prefs &p = g.prefs;
    std::string out = "[GhostReader]\n";
    auto num = [&](const char *k, int v) { out += std::string(k) + "=" + std::to_string(v) + "\n"; };
    num("DarkTheme", p.dark ? 1 : 0);
    if (!p.bodyFace.empty()) out += "BodyFont=" + p.bodyFace + "\n";
    if (!p.codeFace.empty()) out += "CodeFont=" + p.codeFace + "\n";
    num("BodyPt", p.bodyPt);
    num("CodePt", p.codePt);
    num("Narrow", p.narrow ? 1 : 0);
    num("NarrowWidth", p.narrowWidth);
    for (int w = 0; w < 2; w++)
        for (int i = 0; i < NCOLORS; i++) {
            if (!p.hasColor[w][i]) continue;
            char buf[16];
            std::snprintf(buf, sizeof buf, "#%06X", (unsigned)(p.color[w][i] & 0xFFFFFF));
            out += colorKey(w, i) + "=" + buf + "\n";
        }
    num("Zoom", (int)std::lround(g.zoom * 100));
    num("WinW", g.normW);
    num("WinH", g.normH);
    num("Maximized", g.maximized ? 1 : 0);
    mkdirs(configDir());
    FILE *f = fopen(configPath().c_str(), "wb");
    if (f) {
        fwrite(out.data(), 1, out.size(), f);
        fclose(f);
    }
}

// ------------------------------------------------------------------ files ---

static bool validUtf8(const std::string &s) {
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        int len;
        if (c < 0x80) len = 1;
        else if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c >= 0xE0 && c <= 0xEF) len = 3;
        else if (c >= 0xF0 && c <= 0xF4) len = 4;
        else return false;
        if (i + (size_t)len > n) return false;
        for (int k = 1; k < len; k++)
            if (((unsigned char)s[i + (size_t)k] & 0xC0) != 0x80) return false;
        i += (size_t)len;
    }
    return true;
}

static void appendUtf8(std::string &o, unsigned cp) { o += ui::U(std::wstring(1, (wchar_t)cp)); }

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
        appendUtf8(out, cp);
    }
    return out;
}

static std::string cp1252ToUtf8(const std::string &b) {
    static const unsigned hi[32] = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                    0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
    std::string o;
    for (size_t i = 0; i < b.size(); i++) {
        unsigned c = (unsigned char)b[i];
        if (c >= 0x80 && c < 0xA0) c = hi[c - 0x80];
        appendUtf8(o, c);
    }
    return o;
}

static bool readWholeFile(const std::string &path, std::string &out) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 256LL * 1024 * 1024) return false;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string buf;
    char tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf.append(tmp, n);
    fclose(f);
    if (buf.size() >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) out = buf.substr(3);
    else if (buf.size() >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE) out = utf16ToUtf8(buf, 2, false);
    else if (buf.size() >= 2 && (unsigned char)buf[0] == 0xFE && (unsigned char)buf[1] == 0xFF) out = utf16ToUtf8(buf, 2, true);
    else if (validUtf8(buf)) out = buf;
    else out = cp1252ToUtf8(buf);  // not UTF-8: the usual Windows "ANSI" text file
    return true;
}

static bool getFileStamp(const std::string &path, struct timespec &ts, off_t &size) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    ts = st.st_mtim;
    size = st.st_size;
    return true;
}

// ----------------------------------------------------------------- fonts ----

static const char *kDefaultBody = "DejaVu Serif";
static const char *kDefaultMono = "DejaVu Sans Mono";

static std::string pickFace(const std::string &wanted, const char *fallback) {
    if (!wanted.empty() && FontLibrary::get().find(wanted)) return wanted;
    return fallback;
}

// ----------------------------------------------------------------- layout ---

static int sbw() { return std::max(4, (int)std::lround(kScrollBarW * g.dpi / 96.0)); }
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
    g.disp.setTitle(t);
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

// ------------------------------------------------------------- scrolling ----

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
    int bw = sbw();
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
    int bw = sbw();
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

// ------------------------------------------------------------------ find ----

static void ensureVisible(int y, int h) {
    if (y < g.scrollY + 20) setScroll(g.scrollX, y - g.clientH / 3);
    else if (y + h > g.scrollY + g.clientH - 20) setScroll(g.scrollX, y - g.clientH / 3);
}

static void gotoMatch(int idx) {
    if (g.matches.empty()) return;
    int n = (int)g.matches.size();
    g.curMatch = ((idx % n) + n) % n;
    const Match &m = g.matches[(size_t)g.curMatch];
    const Item &it = g.layout.items[(size_t)m.item];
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
                const Item &it = g.layout.items[(size_t)g.matches[i].item];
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

static void openFind() {
    g.findOpen = true;
    g.findFocused = true;
    g.findField.onFocus(true);
    g.findField.selectAll();
    g.findText = g.findField.text;
    runFind(false);
    redraw();
}

static void closeFind() {
    g.findOpen = false;
    g.findFocused = false;
    g.findField.onFocus(false);
    g.matches.clear();
    g.curMatch = -1;
    updateTitle();
    redraw();
}

// -------------------------------------------------------------- clipboard ---

static std::string selectionString() {
    if (!g.hasSel) return "";
    return wideToUtf8(selectedText(g.layout, g.selA, g.selB));
}

static void copySelection() {
    std::string u = selectionString();
    if (!u.empty()) g.disp.setClipboard(u);
}

static void selectAllText() {
    TextPos a, b;
    if (startOfText(g.layout, a) && endOfText(g.layout, b)) {
        g.selA = a;
        g.selB = b;
        g.hasSel = true;
        redraw();
    }
}

// ----------------------------------------------------------------- images ---

struct ImageEntry {
    gr::Image img;
    bool ok = false;
    std::vector<uint8_t> scaled;
    int sw = 0, sh = 0;
};
static std::map<std::string, ImageEntry> g_images;

static void clearImages() { g_images.clear(); }

static bool resolveImagePath(const std::string &url, std::string &out) {
    if (g.path.empty()) return false;
    std::string u = url;
    if (startsWithNoCase(u, "http://") || startsWithNoCase(u, "https://") || startsWithNoCase(u, "ftp://") || startsWithNoCase(u, "data:"))
        return false;  // remote pictures are not fetched
    size_t q = u.find_first_of("?#");
    if (q != std::string::npos) u = u.substr(0, q);
    if (startsWithNoCase(u, "file://")) u = u.substr(7);
    u = percentDecode(u);
    if (u.empty()) return false;
    std::string full = fullPathOf(u[0] == '/' ? u : dirOf(g.path) + u);
    struct stat st;
    if (stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    out = full;
    return true;
}

static bool imageInfo(const std::string &url, int &w, int &h) {
    std::map<std::string, ImageEntry>::iterator it = g_images.find(url);
    if (it == g_images.end()) {
        ImageEntry e;
        std::string path;
        if (resolveImagePath(url, path)) {
            FILE *f = fopen(path.c_str(), "rb");
            if (f) {
                std::string raw;
                char tmp[65536];
                size_t n;
                while ((n = fread(tmp, 1, sizeof tmp, f)) > 0 && raw.size() < 200u * 1024 * 1024) raw.append(tmp, n);
                fclose(f);
                e.ok = gr::decodeImage((const uint8_t *)raw.data(), raw.size(), e.img) && e.img.w > 0 && e.img.h > 0;
            }
        }
        it = g_images.insert(std::make_pair(url, std::move(e))).first;  // failures are cached too
    }
    if (!it->second.ok) return false;
    w = it->second.img.w;
    h = it->second.img.h;
    return true;
}

static void drawImage(Canvas &cv, const std::string &url, int x, int y, int w, int h) {
    std::map<std::string, ImageEntry>::iterator it = g_images.find(url);
    if (it == g_images.end() || !it->second.ok || w <= 0 || h <= 0) return;
    ImageEntry &e = it->second;
    if (e.scaled.empty() || e.sw != w || e.sh != h) {
        if ((long long)w * h > 100LL * 1000 * 1000) return;
        scaleRGBA(e.img, w, h, e.scaled);
        e.sw = w;
        e.sh = h;
    }
    if (e.scaled.size() >= (size_t)w * (size_t)h * 4) blitRGBA(cv, x, y, w, h, e.scaled.data());
}

// ------------------------------------------------------------------ links ---

static void scrollToAnchor(const std::string &frag) {
    std::string f = lowerCopy(percentDecode(frag));
    std::map<std::string, int>::iterator it = g.layout.anchors.find(f);
    if (it != g.layout.anchors.end()) setScroll(g.scrollX, it->second - g.opt.pageTop);
}

// Hands a URL or file to the desktop's opener.  The child tries a few well-known openers.
static void openExternal(const std::string &uri) {
    pid_t pid = fork();
    if (pid != 0) return;  // parent (SIGCHLD is ignored, so there are no zombies)
    int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) {
        dup2(nul, 0);
        dup2(nul, 1);
        dup2(nul, 2);
    }
    setsid();
    execlp("xdg-open", "xdg-open", uri.c_str(), (char *)NULL);
    execlp("gio", "gio", "open", uri.c_str(), (char *)NULL);
    execlp("sensible-browser", "sensible-browser", uri.c_str(), (char *)NULL);
    execlp("x-www-browser", "x-www-browser", uri.c_str(), (char *)NULL);
    _exit(127);
}

static std::string fileUri(const std::string &path) {
    std::string o = "file://";
    for (size_t i = 0; i < path.size(); i++) {
        unsigned char c = (unsigned char)path[i];
        if (std::isalnum(c) || std::strchr("/-_.~", c)) o.push_back((char)c);
        else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            o += b;
        }
    }
    return o;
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
    if (!pathExists(full)) {
        messageBox(kAppName, "Cannot find:\n" + full);
        return;
    }
    std::string ext = extOf(full);
    if (ext == ".md" || ext == ".markdown" || ext == ".mdown" || ext == ".txt") {
        if (loadFile(full, false, true) && !frag.empty()) scrollToAnchor(frag);
        return;
    }
    static const char *safe[] = {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".svg", ".pdf", NULL};
    for (int i = 0; safe[i]; i++)
        if (ext == safe[i]) {
            openExternal(fileUri(full));
            return;
        }
    messageBox(kAppName,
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
    }
}

// --------------------------------------------------------------- prefs ------

static void applyPrefs(bool doRelayout) {
    const Prefs &p = g.prefs;
    g.dark = p.dark;
    g.narrow = p.narrow;
    g.narrowWidthPx = p.narrowWidth;
    g.fontPt = p.bodyPt;
    g.codePt = p.codePt;
    g.bodyFace = pickFace(p.bodyFace, kDefaultBody);
    g.monoFace = pickFace(p.codeFace, kDefaultMono);
    g.meas.setFamilies(g.bodyFace, g.monoFace);
    g.theme = effectiveTheme(p.dark);
    ui::setDark(p.dark);
    if (doRelayout) relayoutKeepPosition();
    redraw();
}

static void setZoom(double z) {
    z = std::min(4.0, std::max(0.4, z));
    if (std::fabs(z - g.zoom) < 1e-6) return;
    g.zoom = z;
    relayoutKeepPosition();
}

static void toggleTheme() {
    g.prefs.dark = !g.prefs.dark;
    applyPrefs(true);
}
static void toggleNarrow() {
    g.prefs.narrow = !g.prefs.narrow;
    applyPrefs(true);
}
static void toggleFullscreen() { g.disp.setFullscreen(!g.fullscreen); }

static void updateClient() {
    g.fullscreen = g.disp.fullscreen();
    g.maximized = g.disp.maximized();
    g.menuH = g.fullscreen ? 0 : ui::fontHeight() + S(10);
    g.winW = g.disp.windowW();
    g.winH = g.disp.windowH();
    g.clientW = g.winW;
    g.clientH = std::max(1, g.winH - g.menuH);
    g.win.resize(g.winW, g.winH);
    g.page.resize(g.clientW, g.clientH);
    if (!g.fullscreen && !g.maximized) {
        g.normW = g.winW;
        g.normH = g.winH;
    }
    relayoutKeepPosition();
}

// ------------------------------------------------------ widget: preview -----

class FontPreview : public ui::Widget {
public:
    SoftMeasurer pm;
    int pt = 12;
    void setFamily(const std::string &fam) { pm.setFamilies(fam, fam); }
    void paint(bool) override {
        ui::UiColors &c = ui::ctx().c;
        Canvas &cv = *ui::ctx().cv;
        fillRect(cv, r.x, r.y, r.w, r.h, c.field);
        frameRect(cv, r.x, r.y, r.w, r.h, c.border);
        int sx0 = cv.cx0, sy0 = cv.cy0, sx1 = cv.cx1, sy1 = cv.cy1;
        cv.setClip(r.x + 1, r.y + 1, r.x + r.w - 1, r.y + r.h - 1);
        FontSpec f;
        f.px = std::max(6, (int)std::lround(pt * g.dpi / 72.0));
        f.flags = 0;
        FontMetrics m = pm.metrics(f);
        std::wstring t = L"The quick brown fox jumps over the lazy dog 0123456789";
        drawText(cv, pm, f, t.data(), (int)t.size(), r.x + S(8), r.y + (r.h - (m.ascent + m.descent)) / 2 + m.ascent, c.fieldText);
        cv.cx0 = sx0, cv.cy0 = sy0, cv.cx1 = sx1, cv.cy1 = sy1;
    }
};

// ----------------------------------------------------------- font picker ----

static void openFontPicker(bool code, std::function<void()> done) {
    std::unique_ptr<ui::Dialog> d(new ui::Dialog());
    d->title = code ? "Code font" : "Body font";
    d->cw = S(440);
    int fh = ui::fontHeight(), rowH = fh + S(10);
    ui::ListBox *list = d->add<ui::ListBox>(0, 0, d->cw, S(220));
    std::vector<std::string> fams;
    const std::vector<FamilyInfo *> &all = FontLibrary::get().families();
    std::string cur = code ? g.monoFace : g.bodyFace;
    int curIdx = 0;
    for (size_t i = 0; i < all.size(); i++) {
        if (code && !all[i]->mono) continue;
        if (all[i]->name == cur) curIdx = (int)fams.size();
        fams.push_back(all[i]->name);
        ui::ListItem it;
        it.text = all[i]->name;
        list->items.push_back(it);
    }
    int y = S(220) + S(10);
    ui::Label *sl = d->add<ui::Label>(0, y, S(60), rowH);
    sl->text = "Size:";
    ui::Spinner *sp = d->add<ui::Spinner>(S(60), y, S(80), rowH);
    sp->minV = 6;
    sp->maxV = 72;
    sp->setValue(code ? g.prefs.codePt : g.prefs.bodyPt, false);
    ui::Label *pl = d->add<ui::Label>(S(150), y, S(40), rowH);
    pl->text = "pt";
    y += rowH + S(8);
    FontPreview *pv = new FontPreview();
    pv->rel = ui::Rect{0, y, d->cw, S(64)};
    d->widgets.push_back(std::unique_ptr<ui::Widget>(pv));
    y += S(64) + S(12);
    ui::Button *ok = d->add<ui::Button>(d->cw - S(180), y, S(84), S(28));
    ok->label = "OK";
    ok->isDefault = true;
    ui::Button *cancel = d->add<ui::Button>(d->cw - S(90), y, S(84), S(28));
    cancel->label = "Cancel";
    d->defaultBtn = ok;
    d->ch = y + S(28);
    d->dim = false;

    auto refresh = [list, fams, pv, sp]() {
        if (list->selected >= 0 && (size_t)list->selected < fams.size()) pv->setFamily(fams[(size_t)list->selected]);
        pv->pt = sp->value;
    };
    list->onSelect = refresh;
    sp->onChange = [refresh](int) { refresh(); };
    if (!fams.empty()) list->select(curIdx, false);
    refresh();

    ui::Dialog *dp = d.get();
    ok->onClick = [=]() {
        if (list->selected >= 0 && (size_t)list->selected < fams.size()) {
            if (code) {
                g.prefs.codeFace = fams[(size_t)list->selected];
                g.prefs.codePt = sp->value;
            } else {
                g.prefs.bodyFace = fams[(size_t)list->selected];
                g.prefs.bodyPt = sp->value;
            }
            applyPrefs(true);
        }
        dp->close();
        if (done) done();
    };
    list->onActivate = ok->onClick;
    cancel->onClick = [dp]() { dp->close(); };
    d->onCancel = [dp]() { dp->close(); };
    pushDialog(std::move(d));
}

// ---------------------------------------------------------- color picker ----

static std::string hexOf(Color c) {
    char b[16];
    std::snprintf(b, sizeof b, "#%06X", (unsigned)(c & 0xFFFFFF));
    return b;
}

static void openColorPicker(int idx, std::function<void()> done) {
    int which = g.prefs.dark ? 0 : 1;
    Theme t = effectiveTheme(g.prefs.dark);
    Color start = themeColorRef(t, idx);
    bool hadColor = g.prefs.hasColor[which][idx];
    Color oldColor = g.prefs.color[which][idx];

    std::unique_ptr<ui::Dialog> d(new ui::Dialog());
    d->title = std::string("Color: ") + kColorLabels[idx];
    d->cw = S(360);
    d->dim = false;
    int fh = ui::fontHeight(), rowH = fh + S(10);
    ui::Swatch *prev = d->add<ui::Swatch>(0, 0, d->cw, S(40));
    prev->focusable = false;
    prev->color = start;
    const char *names[3] = {"Red", "Green", "Blue"};
    ui::Slider *sl[3];
    ui::Label *vl[3];
    int y = S(40) + S(12);
    for (int i = 0; i < 3; i++) {
        ui::Label *l = d->add<ui::Label>(0, y, S(50), rowH);
        l->text = names[i];
        sl[i] = d->add<ui::Slider>(S(54), y, d->cw - S(54) - S(44), rowH);
        sl[i]->value = (int)((start >> (16 - 8 * i)) & 255);
        vl[i] = d->add<ui::Label>(d->cw - S(36), y, S(36), rowH);
        y += rowH + S(4);
    }
    ui::Label *hl = d->add<ui::Label>(0, y, S(50), rowH);
    hl->text = "Hex";
    ui::TextField *hex = d->add<ui::TextField>(S(54), y, S(110), rowH);
    y += rowH + S(14);
    ui::Button *def = d->add<ui::Button>(0, y, S(100), S(28));
    def->label = "Default";
    ui::Button *ok = d->add<ui::Button>(d->cw - S(180), y, S(84), S(28));
    ok->label = "OK";
    ok->isDefault = true;
    ui::Button *cancel = d->add<ui::Button>(d->cw - S(90), y, S(84), S(28));
    cancel->label = "Cancel";
    d->defaultBtn = ok;
    d->ch = y + S(28);

    auto cur = [sl]() -> Color { return ((Color)sl[0]->value << 16) | ((Color)sl[1]->value << 8) | (Color)sl[2]->value; };
    auto syncUi = [=](bool setHex) {
        for (int i = 0; i < 3; i++) vl[i]->text = std::to_string(sl[i]->value);
        prev->color = cur();
        if (setHex) hex->setText(ui::W(hexOf(cur())));
    };
    auto live = [=]() {
        g.prefs.hasColor[which][idx] = true;
        g.prefs.color[which][idx] = cur();
        g.needApply = true;
    };
    for (int i = 0; i < 3; i++)
        sl[i]->onChange = [=](int) {
            syncUi(true);
            live();
        };
    hex->onChange = [=]() {
        std::string s = ui::U(hex->text);
        if (!s.empty() && s[0] == '#') s = s.substr(1);
        if (s.size() == 6) {
            bool okHex = true;
            for (size_t i = 0; i < 6; i++) okHex = okHex && isHex(s[i]);
            if (okHex) {
                unsigned v = (unsigned)strtoul(s.c_str(), NULL, 16);
                for (int i = 0; i < 3; i++) sl[i]->value = (int)((v >> (16 - 8 * i)) & 255);
                syncUi(false);
                live();
            }
        }
    };
    syncUi(true);

    ui::Dialog *dp = d.get();
    ok->onClick = [=]() {
        dp->close();
        if (done) done();
    };
    auto cancelFn = [=]() {
        g.prefs.hasColor[which][idx] = hadColor;
        g.prefs.color[which][idx] = oldColor;
        g.needApply = true;
        dp->close();
        if (done) done();
    };
    cancel->onClick = cancelFn;
    d->onCancel = cancelFn;
    def->onClick = [=]() {
        g.prefs.hasColor[which][idx] = false;
        Theme dt = g.prefs.dark ? Theme::dark() : Theme::light();
        Color v = themeColorRef(dt, idx);
        for (int i = 0; i < 3; i++) sl[i]->value = (int)((v >> (16 - 8 * i)) & 255);
        syncUi(true);
        g.needApply = true;
    };
    pushDialog(std::move(d));
}

// ------------------------------------------------------------- settings -----

struct SettingsUi {
    ui::Radio *dark = NULL, *light = NULL;
    ui::Label *bodyL = NULL, *codeL = NULL;
    ui::GroupBox *colorBox = NULL;
    ui::Swatch *sw[NCOLORS];
    ui::Checkbox *narrow = NULL;
    ui::Spinner *width = NULL;
    bool updating = false;
};
static SettingsUi *g_su = NULL;

static void refreshSettings() {
    SettingsUi *s = g_su;
    if (!s) return;
    s->updating = true;
    s->dark->selected = g.prefs.dark;
    s->light->selected = !g.prefs.dark;
    s->bodyL->text = g.bodyFace + ",  " + std::to_string(g.prefs.bodyPt) + " pt";
    s->codeL->text = g.monoFace + ",  " + std::to_string(g.prefs.codePt) + " pt";
    s->narrow->checked = g.prefs.narrow;
    s->width->setValue(g.prefs.narrowWidth, false);
    s->width->enabled = g.prefs.narrow;
    s->colorBox->title = g.prefs.dark ? "Colors (dark theme)" : "Colors (light theme)";
    Theme t = effectiveTheme(g.prefs.dark);
    for (int i = 0; i < NCOLORS; i++) s->sw[i]->color = themeColorRef(t, i);
    s->updating = false;
}

static void openSettings() {
    if (g_su) return;
    Prefs original = g.prefs;
    SettingsUi *s = new SettingsUi();
    g_su = s;
    std::unique_ptr<ui::Dialog> d(new ui::Dialog());
    d->title = "Settings";
    d->cw = S(520);
    d->dim = false;
    int fh = ui::fontHeight(), rowH = fh + S(10), gt = fh + S(10), gp = S(10), gap = S(10);
    int y = 0;
    ui::GroupBox *gb;

    // theme
    gb = d->add<ui::GroupBox>(0, y, d->cw, gt + rowH + gp);
    gb->title = "Theme";
    s->dark = d->add<ui::Radio>(S(14), y + gt, S(100), rowH);
    s->dark->label = "Dark";
    s->light = d->add<ui::Radio>(S(130), y + gt, S(100), rowH);
    s->light->label = "Light";
    s->dark->group = s->light->group = {s->dark, s->light};
    y += gt + rowH + gp + gap;

    // fonts
    gb = d->add<ui::GroupBox>(0, y, d->cw, gt + 2 * rowH + S(6) + gp);
    gb->title = "Fonts";
    ui::Label *l1 = d->add<ui::Label>(S(14), y + gt, S(90), rowH);
    l1->text = "Body text:";
    s->bodyL = d->add<ui::Label>(S(104), y + gt, S(300), rowH);
    ui::Button *bb = d->add<ui::Button>(d->cw - S(106), y + gt, S(92), rowH);
    bb->label = "Change...";
    ui::Label *l2 = d->add<ui::Label>(S(14), y + gt + rowH + S(6), S(90), rowH);
    l2->text = "Code:";
    s->codeL = d->add<ui::Label>(S(104), y + gt + rowH + S(6), S(300), rowH);
    ui::Button *cb = d->add<ui::Button>(d->cw - S(106), y + gt + rowH + S(6), S(92), rowH);
    cb->label = "Change...";
    y += gt + 2 * rowH + S(6) + gp + gap;

    // colors
    gb = d->add<ui::GroupBox>(0, y, d->cw, gt + 5 * (rowH + S(4)) + gp);
    s->colorBox = gb;
    for (int i = 0; i < NCOLORS; i++) {
        int col = i / 5, row = i % 5;
        int x0 = S(14) + col * (d->cw / 2), yy = y + gt + row * (rowH + S(4));
        ui::Label *l = d->add<ui::Label>(x0, yy, S(130), rowH);
        l->text = kColorLabels[i];
        s->sw[i] = d->add<ui::Swatch>(x0 + S(134), yy + S(2), S(50), rowH - S(4));
        s->sw[i]->onClick = [i]() {
            openColorPicker(i, []() { refreshSettings(); });
        };
    }
    y += gt + 5 * (rowH + S(4)) + gp + gap;

    // reading column
    gb = d->add<ui::GroupBox>(0, y, d->cw, gt + rowH + gp);
    gb->title = "Reading column";
    s->narrow = d->add<ui::Checkbox>(S(14), y + gt, S(210), rowH);
    s->narrow->label = "Narrow reading column";
    ui::Label *wl = d->add<ui::Label>(S(240), y + gt, S(50), rowH);
    wl->text = "Width:";
    s->width = d->add<ui::Spinner>(S(292), y + gt, S(84), rowH);
    s->width->minV = 300;
    s->width->maxV = 3000;
    s->width->step = 10;
    ui::Label *pl = d->add<ui::Label>(S(384), y + gt, S(60), rowH);
    pl->text = "pixels";
    y += gt + rowH + gp + gap + S(4);

    ui::Button *restore = d->add<ui::Button>(0, y, S(140), S(28));
    restore->label = "Restore Defaults";
    ui::Button *ok = d->add<ui::Button>(d->cw - S(180), y, S(84), S(28));
    ok->label = "OK";
    ok->isDefault = true;
    ui::Button *cancel = d->add<ui::Button>(d->cw - S(90), y, S(84), S(28));
    cancel->label = "Cancel";
    d->defaultBtn = ok;
    d->ch = y + S(28);

    ui::Dialog *dp = d.get();
    s->dark->onSelect = s->light->onSelect = [s]() {
        if (s->updating) return;
        g.prefs.dark = s->dark->selected;
        applyPrefs(true);
        refreshSettings();
    };
    bb->onClick = []() { openFontPicker(false, []() { refreshSettings(); }); };
    cb->onClick = []() { openFontPicker(true, []() { refreshSettings(); }); };
    s->narrow->onChange = [s](bool v) {
        if (s->updating) return;
        g.prefs.narrow = v;
        applyPrefs(true);
        refreshSettings();
    };
    s->width->onChange = [s](int v) {
        if (s->updating) return;
        g.prefs.narrowWidth = clampInt(v, 300, 3000);
        if (g.prefs.narrow) g.needApply = true;
    };
    restore->onClick = []() {
        g.prefs = Prefs();
        applyPrefs(true);
        refreshSettings();
    };
    auto finish = [dp, s]() {
        dp->close();
        g_su = NULL;
        // the dialog is deleted right after this event; its widgets (and `s`) go with it
        delete s;
    };
    ok->onClick = [=]() {
        savePrefs();
        finish();
    };
    auto cancelFn = [=]() {
        g.prefs = original;
        applyPrefs(true);
        finish();
    };
    cancel->onClick = cancelFn;
    d->onCancel = cancelFn;
    refreshSettings();
    pushDialog(std::move(d));
}

// ---------------------------------------------------------- file dialog -----

struct FileDlg {
    std::string dir;
    bool all = false, hidden = false;
    ui::ListBox *list = NULL;
    ui::TextField *path = NULL;
    std::vector<std::string> names;
    std::vector<bool> isDir;
    std::function<void(const std::string &)> choose;
    ui::Dialog *dlg = NULL;
};

static bool wantedFile(const std::string &name) {
    std::string e = extOf(name);
    return e == ".md" || e == ".markdown" || e == ".mdown" || e == ".txt";
}

static void fdRefresh(std::shared_ptr<FileDlg> f, const std::string &select = "") {
    f->names.clear();
    f->isDir.clear();
    f->list->items.clear();
    std::vector<std::pair<std::string, bool> > ents;
    DIR *dp = opendir(f->dir.c_str());
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            std::string n = de->d_name;
            if (n == "." || n == "..") continue;
            if (!f->hidden && n[0] == '.') continue;
            bool dir = de->d_type == DT_DIR;
            if (de->d_type == DT_UNKNOWN || de->d_type == DT_LNK) dir = isDirectory(f->dir + n);
            if (!dir && !f->all && !wantedFile(n)) continue;
            ents.push_back(std::make_pair(n, dir));
        }
        closedir(dp);
    }
    std::sort(ents.begin(), ents.end(), [](const std::pair<std::string, bool> &a, const std::pair<std::string, bool> &b) {
        if (a.second != b.second) return a.second;
        return strcasecmp(a.first.c_str(), b.first.c_str()) < 0;
    });
    if (f->dir != "/") {
        f->names.push_back("..");
        f->isDir.push_back(true);
        ui::ListItem it;
        it.text = "..";
        it.dir = true;
        f->list->items.push_back(it);
    }
    int sel = -1;
    for (size_t i = 0; i < ents.size(); i++) {
        f->names.push_back(ents[i].first);
        f->isDir.push_back(ents[i].second);
        ui::ListItem it;
        it.text = ents[i].first + (ents[i].second ? "/" : "");
        it.dir = ents[i].second;
        f->list->items.push_back(it);
        if (ents[i].first == select) sel = (int)f->list->items.size() - 1;
    }
    f->list->top = 0;
    f->list->selected = -1;
    if (sel >= 0) f->list->select(sel, false);
    else if (!f->list->items.empty()) f->list->select(f->dir != "/" && f->list->items.size() > 1 ? 1 : 0, false);
    f->path->setText(ui::W(f->dir));
    redraw();
}

static void fdGo(std::shared_ptr<FileDlg> f, const std::string &dirIn, const std::string &select = "") {
    std::string d = fullPathOf(dirIn);
    if (d.back() != '/') d += "/";
    f->dir = d;
    fdRefresh(f, select);
}

static void fdActivate(std::shared_ptr<FileDlg> f) {
    int i = f->list->selected;
    if (i < 0 || (size_t)i >= f->names.size()) return;
    if (f->isDir[(size_t)i]) {
        if (f->names[(size_t)i] == "..") {
            std::string d = f->dir;
            if (d.size() > 1) d.pop_back();
            std::string leaf = fileNameOf(d);
            fdGo(f, dirOf(d), leaf);
        } else {
            fdGo(f, f->dir + f->names[(size_t)i]);
        }
    } else {
        std::string file = f->dir + f->names[(size_t)i];
        f->dlg->close();
        f->choose(file);
    }
}

static void openFileDialog(std::function<void(const std::string &)> choose) {
    std::shared_ptr<FileDlg> f(new FileDlg());
    f->choose = choose;
    std::unique_ptr<ui::Dialog> d(new ui::Dialog());
    d->title = "Open";
    d->cw = S(560);
    int fh = ui::fontHeight(), rowH = fh + S(10);
    f->dlg = d.get();
    f->path = d->add<ui::TextField>(0, 0, d->cw, rowH);
    f->list = d->add<ui::ListBox>(0, rowH + S(8), d->cw, S(280));
    int y = rowH + S(8) + S(280) + S(10);
    ui::Radio *r1 = d->add<ui::Radio>(0, y, S(260), rowH);
    r1->label = "Markdown and text (*.md, *.txt ...)";
    r1->selected = true;
    ui::Radio *r2 = d->add<ui::Radio>(S(270), y, S(110), rowH);
    r2->label = "All files";
    r1->group = r2->group = {r1, r2};
    ui::Checkbox *hid = d->add<ui::Checkbox>(S(390), y, S(170), rowH);
    hid->label = "Show hidden";
    y += rowH + S(12);
    ui::Button *ok = d->add<ui::Button>(d->cw - S(180), y, S(84), S(28));
    ok->label = "Open";
    ok->isDefault = true;
    ui::Button *cancel = d->add<ui::Button>(d->cw - S(90), y, S(84), S(28));
    cancel->label = "Cancel";
    d->defaultBtn = ok;
    d->ch = y + S(28);
    ui::Dialog *dp = d.get();

    f->list->onActivate = [f]() { fdActivate(f); };
    f->list->onBack = [f]() {
        std::string dd = f->dir;
        if (dd.size() > 1) {
            dd.pop_back();
            fdGo(f, dirOf(dd), fileNameOf(dd));
        }
    };
    ok->onClick = [f]() { fdActivate(f); };
    cancel->onClick = [dp]() { dp->close(); };
    d->onCancel = [dp]() { dp->close(); };
    r1->onSelect = [f, r2]() {
        f->all = r2->selected;
        fdRefresh(f);
    };
    r2->onSelect = r1->onSelect;
    hid->onChange = [f](bool v) {
        f->hidden = v;
        fdRefresh(f);
    };
    f->path->onEnter = [f]() {
        std::string t = ui::U(f->path->text);
        if (!t.empty() && t[0] == '~') t = homeDir() + t.substr(1);
        std::string full = fullPathOf(!t.empty() && t[0] == '/' ? t : f->dir + t);
        if (isDirectory(full)) fdGo(f, full);
        else if (pathExists(full)) {
            f->dlg->close();
            f->choose(full);
        } else {
            messageBox("Open", "Cannot find:\n" + full);
        }
    };
    std::string start = dirOf(g.path);
    if (start.empty() || !isDirectory(start)) {
        char cwd[4096];
        start = getcwd(cwd, sizeof cwd) ? cwd : homeDir();
    }
    fdGo(f, start, fileNameOf(g.path));
    d->setFocus(f->list);
    pushDialog(std::move(d));
}

static void doOpenDialog() {
    openFileDialog([](const std::string &file) {
        if (!loadFile(file, false, true)) messageBox(kAppName, "Could not read that file.");
    });
}

static void showAbout() {
    messageBox(std::string("About ") + kAppName,
               std::string(kAppName) + " " + kVersion + "\n"
               "A read-only Markdown viewer, inspired by KDE GhostWriter.\n\n"
               "\xC2\xA9 2026 Sparc343\n\n"
               "Markdown parsing: cmark-gfm (BSD-2-Clause).\n"
               "Built-in fonts: DejaVu (free license).\n\n"
               "Settings are stored in one file:\n~/.config/GhostReader/settings.conf\n"
               "(Settings > Preferences, or Ctrl+,)");
}

// ------------------------------------------------------------------ menus ---

struct MItem {
    const char *label;  // '_' marks the mnemonic letter
    const char *accel;
    int id;
    bool sep, check;
};
struct MMenu {
    const char *title;
    std::vector<MItem> items;
};

static std::vector<MMenu> &menus() {
    static std::vector<MMenu> m;
    if (m.empty()) {
        m.push_back({"_File",
                     {{"_Open...", "Ctrl+O", IDM_OPEN, false, false},
                      {"_Reload", "F5", IDM_RELOAD, false, false},
                      {"_Close", "Ctrl+W", IDM_CLOSE, false, false},
                      {"", "", 0, true, false},
                      {"_Back", "Alt+Left", IDM_BACK, false, false},
                      {"_Forward", "Alt+Right", IDM_FORWARD, false, false},
                      {"", "", 0, true, false},
                      {"E_xit", "Ctrl+Q", IDM_EXIT, false, false}}});
        m.push_back({"_Edit",
                     {{"_Copy", "Ctrl+C", IDM_COPY, false, false},
                      {"Select _All", "Ctrl+A", IDM_SELALL, false, false},
                      {"", "", 0, true, false},
                      {"_Find...", "Ctrl+F", IDM_FIND, false, false},
                      {"Find _Next", "F3", IDM_FINDNEXT, false, false},
                      {"Find _Previous", "Shift+F3", IDM_FINDPREV, false, false}}});
        m.push_back({"_View",
                     {{"Zoom _In", "Ctrl++", IDM_ZOOMIN, false, false},
                      {"Zoom _Out", "Ctrl+-", IDM_ZOOMOUT, false, false},
                      {"_Actual Size", "Ctrl+0", IDM_ZOOMRESET, false, false},
                      {"", "", 0, true, false},
                      {"_Dark Theme", "Ctrl+T", IDM_THEME, false, true},
                      {"_Narrow Reading Column", "Ctrl+N", IDM_NARROW, false, true},
                      {"_Full Screen", "F11", IDM_FULLSCREEN, false, true}}});
        m.push_back({"_Settings", {{"_Preferences...", "Ctrl+,", IDM_SETTINGS, false, false}}});
        m.push_back({"_Help", {{"_About GhostReader", "", IDM_ABOUT, false, false}}});
    }
    return m;
}

static bool itemEnabled(const MItem &it) {
    switch (it.id) {
        case IDM_RELOAD:
        case IDM_CLOSE: return !g.path.empty();
        case IDM_BACK: return !g.back.empty();
        case IDM_FORWARD: return !g.forward.empty();
        case IDM_COPY: return g.hasSel;
        default: return true;
    }
}
static bool itemChecked(const MItem &it) {
    if (it.id == IDM_THEME) return g.dark;
    if (it.id == IDM_NARROW) return g.narrow;
    if (it.id == IDM_FULLSCREEN) return g.fullscreen;
    return false;
}

static std::wstring plainLabel(const char *s, int *mnemonic = NULL) {
    std::wstring w = ui::W(s), o;
    if (mnemonic) *mnemonic = -1;
    for (size_t i = 0; i < w.size(); i++) {
        if (w[i] == L'_' && i + 1 < w.size()) {
            if (mnemonic) *mnemonic = (int)o.size();
            continue;
        }
        o.push_back(w[i]);
    }
    return o;
}

static int barX(int i) {
    int x = S(4);
    for (int k = 0; k < i; k++) x += ui::textWidth(plainLabel(menus()[(size_t)k].title)) + S(18);
    return x;
}
static int barW(int i) { return ui::textWidth(plainLabel(menus()[(size_t)i].title)) + S(18); }

struct PopupGeom {
    int x, y, w, h, rowH, sepH;
};
static PopupGeom popupGeom(int m) {
    const MMenu &mm = menus()[(size_t)m];
    PopupGeom p;
    int lw = 0, aw = 0;
    p.rowH = ui::fontHeight() + S(8);
    p.sepH = S(9);
    int h = S(4) * 2;
    for (size_t i = 0; i < mm.items.size(); i++) {
        const MItem &it = mm.items[i];
        if (it.sep) {
            h += p.sepH;
            continue;
        }
        lw = std::max(lw, ui::textWidth(plainLabel(it.label)));
        aw = std::max(aw, ui::textWidth(ui::W(it.accel)));
        h += p.rowH;
    }
    p.w = S(26) + lw + (aw ? S(36) + aw : 0) + S(16);
    p.h = h;
    p.x = barX(m);
    p.y = g.menuH;
    if (p.x + p.w > g.winW) p.x = std::max(0, g.winW - p.w);
    return p;
}
static int popupItemAt(int m, int x, int y) {
    PopupGeom p = popupGeom(m);
    if (x < p.x || x >= p.x + p.w || y < p.y || y >= p.y + p.h) return -1;
    int yy = p.y + S(4);
    const MMenu &mm = menus()[(size_t)m];
    for (size_t i = 0; i < mm.items.size(); i++) {
        int h = mm.items[i].sep ? p.sepH : p.rowH;
        if (y >= yy && y < yy + h) return mm.items[i].sep ? -1 : (int)i;
        yy += h;
    }
    return -1;
}

static void runCommand(int id);

static void closeMenu() {
    g.menuOpen = -1;
    g.menuSel = -1;
    redraw();
}

static void openMenu(int m, bool selectFirst) {
    g.menuOpen = m;
    g.menuSel = -1;
    if (selectFirst) {
        const MMenu &mm = menus()[(size_t)m];
        for (size_t i = 0; i < mm.items.size(); i++)
            if (!mm.items[i].sep && itemEnabled(mm.items[i])) {
                g.menuSel = (int)i;
                break;
            }
    }
    redraw();
}

static void menuStep(int dir) {
    const MMenu &mm = menus()[(size_t)g.menuOpen];
    int n = (int)mm.items.size();
    int i = g.menuSel;
    for (int k = 0; k < n; k++) {
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        if (!mm.items[(size_t)i].sep && itemEnabled(mm.items[(size_t)i])) {
            g.menuSel = i;
            break;
        }
    }
    redraw();
}

static void paintMenus() {
    Canvas &cv = g.win;
    ui::UiColors &c = ui::ctx().c;
    ui::ctx().cv = &cv;
    if (g.menuH > 0) {
        fillRect(cv, 0, 0, g.winW, g.menuH, c.panel);
        hline(cv, 0, g.winW, g.menuH - 1, c.border);
        for (size_t i = 0; i < menus().size(); i++) {
            int x = barX((int)i), w = barW((int)i);
            if ((int)i == g.menuOpen) fillRect(cv, x, 1, w, g.menuH - 2, c.menuHover);
            else if ((int)i == g.menuHover && g.menuOpen < 0) fillRect(cv, x, 1, w, g.menuH - 2, c.hover);
            int mn;
            std::wstring t = plainLabel(menus()[i].title, &mn);
            int tx = x + S(9), base = (g.menuH - ui::fontHeight()) / 2 + ui::fontAscent();
            Color tc = (int)i == g.menuOpen ? c.accentText : c.text;
            ui::drawStr(t, tx, base, tc);
            if (mn >= 0) {
                int ux = tx + ui::textWidth(t.substr(0, (size_t)mn)), uw = ui::textWidth(t.substr((size_t)mn, 1));
                hline(cv, ux, ux + uw, base + 2, tc);
            }
        }
    }
    if (g.menuOpen >= 0) {
        PopupGeom p = popupGeom(g.menuOpen);
        const MMenu &mm = menus()[(size_t)g.menuOpen];
        blendRect(cv, p.x + S(3), p.y + S(3), p.w, p.h, 0x000000, 80);
        fillRect(cv, p.x, p.y, p.w, p.h, c.menuBg);
        frameRect(cv, p.x, p.y, p.w, p.h, c.border);
        int y = p.y + S(4);
        for (size_t i = 0; i < mm.items.size(); i++) {
            const MItem &it = mm.items[i];
            if (it.sep) {
                hline(cv, p.x + S(6), p.x + p.w - S(6), y + p.sepH / 2, c.border);
                y += p.sepH;
                continue;
            }
            bool en = itemEnabled(it), sel = (int)i == g.menuSel && en;
            if (sel) fillRect(cv, p.x + 1, y, p.w - 2, p.rowH, c.menuHover);
            Color tc = !en ? c.textDim : (sel ? c.accentText : c.text);
            int base = y + (p.rowH - ui::fontHeight()) / 2 + ui::fontAscent();
            int mn;
            std::wstring t = plainLabel(it.label, &mn);
            int tx = p.x + S(26);
            ui::drawStr(t, tx, base, tc);
            if (mn >= 0) {
                int ux = tx + ui::textWidth(t.substr(0, (size_t)mn)), uw = ui::textWidth(t.substr((size_t)mn, 1));
                hline(cv, ux, ux + uw, base + 2, tc);
            }
            if (it.accel[0]) {
                std::wstring a = ui::W(it.accel);
                ui::drawStr(a, p.x + p.w - S(14) - ui::textWidth(a), base, sel ? c.accentText : c.textDim);
            }
            if (it.check && itemChecked(it)) ui::drawCheckMark(cv, p.x + S(5), y + (p.rowH - S(14)) / 2, S(14), tc);
            y += p.rowH;
        }
    }
}

static void runCommand(int id) {
    switch (id) {
        case IDM_OPEN: doOpenDialog(); break;
        case IDM_RELOAD:
            if (!g.path.empty()) loadFile(g.path, true, false);
            break;
        case IDM_CLOSE: closeDocument(); break;
        case IDM_BACK: goBack(); break;
        case IDM_FORWARD: goForward(); break;
        case IDM_EXIT: g.quit = true; break;
        case IDM_COPY: copySelection(); break;
        case IDM_SELALL: selectAllText(); break;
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

// --------------------------------------------------------------- painting ---

static void paintScrollbars() {
    IRect track, thumb;
    int s = std::max(1, g.dpi / 96);
    if (vBar(track, thumb))
        fillRoundRect(g.page, thumb.left + 2 * s, thumb.top, thumb.right - 1 * s, thumb.bottom, 3.0 * s,
                      (g.hoverV || g.dragV) ? g.theme.scrollThumbHover : g.theme.scrollThumb);
    if (hBar(track, thumb))
        fillRoundRect(g.page, thumb.left, thumb.top + 2 * s, thumb.right, thumb.bottom - 1 * s, 3.0 * s,
                      (g.hoverH || g.dragH) ? g.theme.scrollThumbHover : g.theme.scrollThumb);
}

static void layoutFind() {
    int h = ui::fontHeight() + S(10);
    int w = std::min(S(280), std::max(S(120), g.winW - S(60)));
    int x = g.winW - sbw() - S(10) - w;
    g.findField.r = ui::Rect{x, g.menuH + S(8), w, h};
}

static void paintFindBox() {
    if (!g.findOpen) return;
    Canvas &cv = g.win;
    ui::UiColors &c = ui::ctx().c;
    layoutFind();
    std::wstring info;
    if (!g.findText.empty()) info = g.matches.empty() ? L"no matches" : ui::W(std::to_string(g.curMatch + 1) + " of " + std::to_string(g.matches.size()));
    int iw = ui::textWidth(info);
    ui::Rect f = g.findField.r;
    int px = f.x - iw - S(22), pw = f.w + iw + S(22) + S(8);
    fillRoundRect(cv, px, f.y - S(4), px + pw, f.y + f.h + S(4), S(4), c.panel);
    strokeRoundRect(cv, px + 0.5, f.y - S(4) + 0.5, px + pw - 0.5, f.y + f.h + S(4) - 0.5, S(4), 1.0, c.border);
    if (iw) ui::drawStr(info, px + S(10), f.y + (f.h - ui::fontHeight()) / 2 + ui::fontAscent(), c.textDim);
    g.findField.paint(g.findFocused && g.dialogs.empty());
}

static void paintAll() {
    if (g.win.w <= 0 || g.win.h <= 0) return;
    ui::ctx().cv = &g.win;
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
    g.page.resetClip();
    paintPage(g.page, g.clientW, g.clientH, st, drawImage);
    paintScrollbars();
    g.meas.trimCaches();
    g.win.resetClip();
    for (int y = 0; y < g.clientH && g.menuH + y < g.winH; y++)
        std::memcpy(g.win.row(g.menuH + y), g.page.row(y), (size_t)g.clientW * 4);
    if (g.menuH > 0 || g.menuOpen >= 0) paintMenus();
    paintFindBox();
    for (size_t i = 0; i < g.dialogs.size(); i++) g.dialogs[i]->paint();
    g.win.resetClip();
    g.disp.present(g.win.px.data(), g.win.w, 0, 0, g.win.w, g.win.h);
    g.dirty = false;
}

// ------------------------------------------------------------ mouse / keys --

static void updateDragSelection(int cx, int cy) {
    TextPos p;
    if (hitText(g.layout, g.meas, cx + g.scrollX, cy + g.scrollY, p)) {
        g.selB = p;
        g.hasSel = true;
        redraw();
    }
}

static void updateCursor(int x, int y) {
    IRect t, th;
    if ((vBar(t, th) && ptIn(t, x, y)) || (hBar(t, th) && ptIn(t, x, y))) return g.disp.setCursor(xw::CUR_ARROW);
    int dx = x + g.scrollX, dy = y + g.scrollY;
    if (linkAt(g.layout, dx, dy) >= 0) return g.disp.setCursor(xw::CUR_HAND);
    for (size_t i = 0; i < g.layout.items.size(); i++) {
        const Item &it = g.layout.items[i];
        if (it.kind == IK_TEXT && it.selectable && dx >= it.x && dx < it.x + it.w && dy >= it.y && dy < it.y + it.h)
            return g.disp.setCursor(xw::CUR_TEXT);
    }
    g.disp.setCursor(xw::CUR_ARROW);
}

static void autoscrollTick() {
    if (!g.dragging) return;
    int dy = 0;
    if (g.lastY < 0) dy = std::max(-lineStep(), g.lastY);
    else if (g.lastY > g.clientH) dy = std::min(lineStep(), g.lastY - g.clientH);
    if (dy != 0) {
        scrollBy(0, dy);
        if (g.moved) updateDragSelection(g.lastX, g.lastY);
    }
}

static void onPress(int x, int y, int clicks) {
    g.findFocused = false;
    g.findField.onFocus(false);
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
    TextPos p;
    if (!hitText(g.layout, g.meas, x + g.scrollX, y + g.scrollY, p)) {
        clearSelection();
        redraw();
        return;
    }
    if (clicks >= 2) {  // double click = word, triple click = paragraph
        g.dragging = false;
        TextPos a, b;
        if (clicks == 2) wordAt(g.layout, p, a, b);
        else blockAt(g.layout, p, a, b);
        g.selA = a;
        g.selB = b;
        g.hasSel = !(a == b);
        if (g.hasSel) g.disp.setPrimary(selectionString());
        redraw();
        return;
    }
    g.selA = g.selB = p;
    g.hasSel = false;
    g.dragging = true;
    g.moved = false;
    g.downX = x;
    g.downY = y;
    redraw();
}

static void onRelease(int x, int y) {
    bool wasDrag = g.dragging;
    g.dragV = g.dragH = false;
    g.dragging = false;
    if (wasDrag && !g.moved) {
        int lk = linkAt(g.layout, x + g.scrollX, y + g.scrollY);
        clearSelection();
        redraw();
        if (lk >= 0) activateLink(g.layout.links[(size_t)lk]);
    } else if (wasDrag && g.hasSel) {
        g.disp.setPrimary(selectionString());
    }
    redraw();
}

static void onMotion(int x, int y) {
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
        return;
    }
    if (g.dragH && hBar(t, th)) {
        int len = (t.right - t.left) - (th.right - th.left);
        if (len > 0) {
            int pos = std::min(std::max(0, x - g.dragOffset - t.left), len);
            setScroll((int)((double)pos / len * maxScrollX()), g.scrollY);
        }
        return;
    }
    if (g.dragging) {
        if (std::abs(x - g.downX) > 3 || std::abs(y - g.downY) > 3) g.moved = true;
        if (g.moved) updateDragSelection(x, y);
    } else {
        updateCursor(x, y);
    }
}

static void onWheel(const xw::Event &e) {
    bool ctrl = (e.state & xw::MOD_CTRL) != 0, shift = (e.state & xw::MOD_SHIFT) != 0;
    double dx = e.dx, dy = e.dy;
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
}

static int mnemonicMenu(uint32_t ks) {
    if (ks >= 'A' && ks <= 'Z') ks += 32;
    for (size_t i = 0; i < menus().size(); i++) {
        int mn;
        std::wstring t = plainLabel(menus()[i].title, &mn);
        if (mn >= 0 && (uint32_t)(t[(size_t)mn] | 0x20) == ks) return (int)i;
    }
    return -1;
}

static void onKey(const xw::Event &e) {
    uint32_t k = e.keysym;
    bool ctrl = (e.state & xw::MOD_CTRL) != 0, shift = (e.state & xw::MOD_SHIFT) != 0, alt = (e.state & xw::MOD_ALT) != 0;
    if (g.menuOpen >= 0) {
        const MMenu &mm = menus()[(size_t)g.menuOpen];
        switch (k) {
            case xw::KS_Escape: closeMenu(); return;
            case xw::KS_Down: menuStep(1); return;
            case xw::KS_Up: menuStep(-1); return;
            case xw::KS_Left: openMenu((g.menuOpen + (int)menus().size() - 1) % (int)menus().size(), true); return;
            case xw::KS_Right: openMenu((g.menuOpen + 1) % (int)menus().size(), true); return;
            case xw::KS_Return:
            case xw::KS_KP_Enter:
            case ' ':
                if (g.menuSel >= 0 && itemEnabled(mm.items[(size_t)g.menuSel])) {
                    int id = mm.items[(size_t)g.menuSel].id;
                    closeMenu();
                    runCommand(id);
                }
                return;
            default: break;
        }
        // mnemonic letters inside the open menu
        for (size_t i = 0; i < mm.items.size(); i++) {
            if (mm.items[i].sep) continue;
            int mn;
            std::wstring t = plainLabel(mm.items[i].label, &mn);
            if (mn >= 0 && (uint32_t)(t[(size_t)mn] | 0x20) == (k | 0x20) && itemEnabled(mm.items[i])) {
                int id = mm.items[i].id;
                closeMenu();
                runCommand(id);
                return;
            }
        }
        closeMenu();
        return;
    }
    if (g.findOpen && g.findFocused) {
        if (k == xw::KS_Return || k == xw::KS_KP_Enter || k == xw::KS_F3) {
            gotoMatch(g.curMatch + (shift ? -1 : 1));
            return;
        }
        if (k == xw::KS_Escape) {
            closeFind();
            return;
        }
        if (ctrl && (k == 'f' || k == 'F')) {
            openFind();
            return;
        }
        g.findField.key(e);
        return;
    }
    if (alt && !ctrl && g.menuH > 0) {
        int m = mnemonicMenu(k);
        if (m >= 0) {
            openMenu(m, true);
            return;
        }
    }
    if (k == xw::KS_F10 && g.menuH > 0) {
        openMenu(0, true);
        return;
    }
    if (ctrl && !alt) {
        uint32_t lk = (k >= 'A' && k <= 'Z') ? k + 32 : k;
        switch (lk) {
            case 'o': runCommand(IDM_OPEN); return;
            case 'r': runCommand(IDM_RELOAD); return;
            case 'w': runCommand(IDM_CLOSE); return;
            case 'q': runCommand(IDM_EXIT); return;
            case 'c': runCommand(IDM_COPY); return;
            case 'a': runCommand(IDM_SELALL); return;
            case 'f': runCommand(IDM_FIND); return;
            case 't': runCommand(IDM_THEME); return;
            case 'n': runCommand(IDM_NARROW); return;
            case ',': runCommand(IDM_SETTINGS); return;
            case '+':
            case '=':
            case xw::KS_KP_Add: runCommand(IDM_ZOOMIN); return;
            case '-':
            case xw::KS_KP_Subtract: runCommand(IDM_ZOOMOUT); return;
            case '0':
            case xw::KS_KP_0: runCommand(IDM_ZOOMRESET); return;
            case xw::KS_F4: runCommand(IDM_CLOSE); return;
            default: break;
        }
    }
    if (alt) {
        if (k == xw::KS_Left) goBack();
        else if (k == xw::KS_Right) goForward();
        return;
    }
    switch (k) {
        case xw::KS_F5: runCommand(IDM_RELOAD); return;
        case xw::KS_F3: runCommand(shift ? IDM_FINDPREV : IDM_FINDNEXT); return;
        case xw::KS_F11: runCommand(IDM_FULLSCREEN); return;
        case xw::KS_Up: scrollBy(0, -lineStep()); return;
        case xw::KS_Down: scrollBy(0, lineStep()); return;
        case xw::KS_Left: scrollBy(-lineStep(), 0); return;
        case xw::KS_Right: scrollBy(lineStep(), 0); return;
        case xw::KS_PageUp: scrollBy(0, -(g.clientH - lineStep())); return;
        case xw::KS_PageDown: scrollBy(0, g.clientH - lineStep()); return;
        case ' ': scrollBy(0, (shift ? -1 : 1) * (g.clientH - lineStep())); return;
        case xw::KS_Home: setScroll(g.scrollX, 0); return;
        case xw::KS_End: setScroll(g.scrollX, maxScrollY()); return;
        case xw::KS_BackSpace: goBack(); return;
        case xw::KS_Escape:
            if (g.findOpen) closeFind();
            else if (g.fullscreen) toggleFullscreen();
            else if (g.hasSel) {
                clearSelection();
                redraw();
            }
            return;
        default: break;
    }
}

// Where a dropped file was named: first line of a text/uri-list (or a plain path).
static std::string dropPath(const std::string &text) {
    std::string line = text;
    size_t nl = line.find_first_of("\r\n");
    if (nl != std::string::npos) line = line.substr(0, nl);
    if (startsWithNoCase(line, "file://")) {
        line = line.substr(7);
        if (!line.empty() && line[0] != '/') {  // file://host/path
            size_t sl = line.find('/');
            line = sl == std::string::npos ? "" : line.substr(sl);
        }
        return percentDecode(line);
    }
    return !line.empty() && line[0] == '/' ? line : "";
}

static void watchTick() {
    if (!g.path.empty() && !g.dragging) {
        struct timespec ts;
        off_t sz;
        if (getFileStamp(g.path, ts, sz) && (ts.tv_sec != g.lastWrite.tv_sec || ts.tv_nsec != g.lastWrite.tv_nsec || sz != g.lastSize)) {
            std::string src;
            if (readWholeFile(g.path, src)) showText(src, g.path, true);
        }
    }
}

// ----------------------------------------------------------------- events ---

struct ClickTracker {
    long long t = 0;
    int x = -100, y = -100, n = 0;
};
static ClickTracker g_click;

static int countClicks(int x, int y) {
    long long now = ui::nowMs();
    if (now - g_click.t < 450 && std::abs(x - g_click.x) < 5 && std::abs(y - g_click.y) < 5) g_click.n = g_click.n >= 3 ? 1 : g_click.n + 1;
    else g_click.n = 1;
    g_click.t = now;
    g_click.x = x;
    g_click.y = y;
    return g_click.n;
}

static void reapDialogs() {
    for (size_t i = 0; i < g.dialogs.size();) {
        if (g.dialogs[i]->finished) {
            g.dialogs.erase(g.dialogs.begin() + (long)i);
            redraw();
        } else {
            i++;
        }
    }
}

static void handleEvent(const xw::Event &e) {
    switch (e.type) {
        case xw::EV_EXPOSE: redraw(); return;
        case xw::EV_CLOSE: g.quit = true; return;
        case xw::EV_RESIZE:
        case xw::EV_WMSTATE: updateClient(); return;
        case xw::EV_PASTE:
            if (ui::g_pasteTarget) {
                ui::TextField *t = ui::g_pasteTarget;
                ui::g_pasteTarget = NULL;
                t->insert(ui::W(e.text));
                redraw();
            }
            return;
        case xw::EV_DROP: {
            std::string f = dropPath(e.text);
            if (!f.empty() && g.dialogs.empty()) {
                if (!loadFile(f, false, true)) messageBox(kAppName, "Could not read:\n" + f);
            }
            return;
        }
        default: break;
    }

    // modal dialogs take everything
    if (!g.dialogs.empty()) {
        ui::Dialog *top = g.dialogs.back().get();
        int clicks = 1;
        if (e.type == xw::EV_BUTTON_DOWN && e.button == 1) clicks = countClicks(e.x, e.y);
        if (e.type == xw::EV_KEY || e.type == xw::EV_BUTTON_DOWN || e.type == xw::EV_BUTTON_UP || e.type == xw::EV_MOTION || e.type == xw::EV_WHEEL) {
            if (e.type == xw::EV_BUTTON_DOWN && e.button != 1) return;
            top->event(e, clicks);
            reapDialogs();
            redraw();
        }
        return;
    }

    switch (e.type) {
        case xw::EV_KEY: onKey(e); redraw(); return;
        case xw::EV_BUTTON_DOWN: {
            if (e.button != 1) return;
            int clicks = countClicks(e.x, e.y);
            // menu bar and popup
            if (g.menuOpen >= 0) {
                int it = popupItemAt(g.menuOpen, e.x, e.y);
                if (it >= 0) {
                    const MItem &mi = menus()[(size_t)g.menuOpen].items[(size_t)it];
                    if (itemEnabled(mi)) {
                        int id = mi.id;
                        closeMenu();
                        runCommand(id);
                    }
                    return;
                }
                if (g.menuH > 0 && e.y < g.menuH) {
                    for (size_t i = 0; i < menus().size(); i++)
                        if (e.x >= barX((int)i) && e.x < barX((int)i) + barW((int)i)) {
                            if ((int)i == g.menuOpen) closeMenu();
                            else openMenu((int)i, false);
                            return;
                        }
                }
                closeMenu();
                return;
            }
            if (g.menuH > 0 && e.y < g.menuH) {
                for (size_t i = 0; i < menus().size(); i++)
                    if (e.x >= barX((int)i) && e.x < barX((int)i) + barW((int)i)) {
                        openMenu((int)i, false);
                        return;
                    }
                return;
            }
            if (g.findOpen && g.findField.r.contains(e.x, e.y)) {
                g.findFocused = true;
                g.findField.onFocus(true);
                g.findField.mouse(0, e.x, e.y, 1, clicks);
                redraw();
                return;
            }
            onPress(e.x, e.y - g.menuH, clicks);
            return;
        }
        case xw::EV_BUTTON_UP:
            if (e.button != 1) return;
            g.findField.mouse(1, e.x, e.y, 1, 1);
            onRelease(e.x, e.y - g.menuH);
            return;
        case xw::EV_MOTION: {
            if (g.menuOpen >= 0) {
                int it = popupItemAt(g.menuOpen, e.x, e.y);
                if (it >= 0 && it != g.menuSel && itemEnabled(menus()[(size_t)g.menuOpen].items[(size_t)it])) {
                    g.menuSel = it;
                    redraw();
                } else if (it < 0 && g.menuSel >= 0 && !(e.y >= g.menuH)) {
                    g.menuSel = -1;
                    redraw();
                }
                if (g.menuH > 0 && e.y < g.menuH)
                    for (size_t i = 0; i < menus().size(); i++)
                        if (e.x >= barX((int)i) && e.x < barX((int)i) + barW((int)i) && (int)i != g.menuOpen) openMenu((int)i, false);
                return;
            }
            int hv = -1;
            if (g.menuH > 0 && e.y < g.menuH)
                for (size_t i = 0; i < menus().size(); i++)
                    if (e.x >= barX((int)i) && e.x < barX((int)i) + barW((int)i)) hv = (int)i;
            if (hv != g.menuHover) {
                g.menuHover = hv;
                redraw();
            }
            if (g.findOpen && g.findFocused && (e.state & xw::BTN1)) {
                g.findField.mouse(2, e.x, e.y, 1, 1);
                redraw();
            }
            if (g.menuH > 0 && e.y < g.menuH) {
                g.disp.setCursor(xw::CUR_ARROW);
                return;
            }
            if (g.findOpen && g.findField.r.contains(e.x, e.y)) {
                g.disp.setCursor(xw::CUR_TEXT);
                return;
            }
            onMotion(e.x, e.y - g.menuH);
            return;
        }
        case xw::EV_LEAVE:
            if (g.hoverV || g.hoverH || g.menuHover >= 0) {
                g.hoverV = g.hoverH = false;
                g.menuHover = -1;
                redraw();
            }
            return;
        case xw::EV_WHEEL:
            if (g.menuOpen >= 0) return;
            onWheel(e);
            return;
        case xw::EV_BACK: goBack(); return;
        case xw::EV_FORWARD: goForward(); return;
        default: return;
    }
}

// ------------------------------------------------------------------- main ---

static void crashHandler(int sig) {
    const char msg[] = "\nGhostReader crashed.  Backtrace (look up the addresses with: addr2line -f -C -e ./GhostReader):\n";
    ssize_t ignored = write(2, msg, sizeof msg - 1);
    (void)ignored;
    void *frames[64];
    int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void installCrashHandler() {
    static char altStack[64 * 1024];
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
    backtrace(warm, 2);
}

static void setWindowIcon() {
    size_t n = 0;
    const unsigned char *png = embeddedIconPng(&n);
    gr::Image img;
    if (!gr::decodeImage(png, n, img)) return;
    std::vector<std::vector<uint32_t> > imgs;
    std::vector<std::pair<int, int> > sizes;
    int want[] = {64, 48, 32, 16};
    for (int k = 0; k < 4; k++) {
        std::vector<uint8_t> out;
        scaleRGBA(img, want[k], want[k], out);
        std::vector<uint32_t> px((size_t)want[k] * (size_t)want[k]);
        for (size_t i = 0; i < px.size(); i++)
            px[i] = ((uint32_t)out[i * 4 + 3] << 24) | ((uint32_t)out[i * 4] << 16) | ((uint32_t)out[i * 4 + 1] << 8) | out[i * 4 + 2];
        imgs.push_back(px);
        sizes.push_back(std::make_pair(want[k], want[k]));
    }
    g.disp.setIcon(imgs, sizes);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--reset") == 0) {
            std::string p = configPath();
            int r = remove(p.c_str());
            std::printf(r == 0 || !pathExists(p) ? "All GhostReader settings were removed (%s).\n" : "Could not remove %s\n", p.c_str());
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("%s %s\n", kAppName, kVersion);
            return 0;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    installCrashHandler();
    cmark_gfm_core_extensions_ensure_registered();

    std::string startFile;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-' && startFile.empty()) startFile = argv[i];

    Ini ini = readIni(configPath());
    loadPrefs(ini);
    int winW = clampInt(iniInt(ini, "WinW", 1000), 300, 10000), winH = clampInt(iniInt(ini, "WinH", 800), 200, 10000);
    bool wasMax = iniInt(ini, "Maximized", 0) != 0;
    g.normW = winW;
    g.normH = winH;

    std::string err;
    if (!g.disp.open(err)) {
        std::fprintf(stderr, "GhostReader: %s\n", err.c_str());
        return 1;
    }
    g.dpi = g.disp.screenDpi();
    if (g.dpi < 72) g.dpi = 96;
    FontLibrary::get().loadBuiltin();
    ui::init(&g.disp, g.dpi / 96.0, g.prefs.dark);
    g.findField.onChange = []() {
        g.findText = g.findField.text;
        runFind(false);
    };

    if (!g.disp.createWindow(kAppName, winW, winH, S(320), S(200), wasMax)) {
        std::fprintf(stderr, "GhostReader: could not create the window.\n");
        return 1;
    }
    setWindowIcon();
    g.meas.imageHook = imageInfo;
    applyPrefs(false);
    g.winW = g.disp.windowW();
    g.winH = g.disp.windowH();
    g.disp.mapWindow();
    updateClient();

    bool loaded = false;
    if (!startFile.empty()) loaded = loadFile(startFile, false, false);
    if (!loaded) showText(kWelcome, "", false);
    if (!startFile.empty() && !loaded) messageBox(kAppName, "Could not read:\n" + startFile);

    long long nextWatch = ui::nowMs() + 1000, nextAuto = 0;
    bool lastCaret = true;
    while (!g.quit && g.disp.alive()) {
        g.disp.flush();
        bool caretNeeded = !g.dialogs.empty() || (g.findOpen && g.findFocused);
        long long now = ui::nowMs();
        long long wake = nextWatch - now;
        if (g.dragging) wake = std::min<long long>(wake, std::max<long long>(0, nextAuto - now));
        if (caretNeeded) wake = std::min<long long>(wake, 120);
        if (g.dirty) wake = 0;
        struct pollfd pf = {g.disp.fd(), POLLIN, 0};
        poll(&pf, 1, (int)std::max<long long>(0, std::min<long long>(wake, 1000)));
        if (!g.disp.pump()) break;
        xw::Event ev;
        while (g.disp.next(ev)) handleEvent(ev);
        now = ui::nowMs();
        if (now >= nextWatch) {
            nextWatch = now + 1000;
            watchTick();
        }
        if (g.dragging && now >= nextAuto) {
            nextAuto = now + 40;
            autoscrollTick();
        }
        if (caretNeeded) {
            bool cv = ui::caretVisible();
            if (cv != lastCaret) {
                lastCaret = cv;
                redraw();
            }
        }
        if (g.needApply) {
            g.needApply = false;
            applyPrefs(true);
            refreshSettings();
        }
        if (g.dirty) paintAll();
    }
    savePrefs();
    clearImages();
    if (g.doc) cmark_node_free(g.doc);
    return 0;
}
