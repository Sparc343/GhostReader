#include "ui.h"

#include <time.h>

#include <algorithm>
#include <cstring>

namespace ui {

using namespace mdr;

static Ctx g_ctx;
Ctx &ctx() { return g_ctx; }
TextField *g_pasteTarget = NULL;
static long long g_lastInput = 0;

long long nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool caretVisible() { return ((nowMs() - g_lastInput) / 530) % 2 == 0; }
static void touchInput() { g_lastInput = nowMs(); }

UiColors UiColors::forTheme(bool dark) {
    UiColors c;
    if (dark) {
        c.bg = 0x2b2b2b;
        c.panel = 0x353535;
        c.text = 0xe6e6e6;
        c.textDim = 0x9a9a9a;
        c.border = 0x5a5a5a;
        c.field = 0x1e1e1e;
        c.fieldText = 0xf0f0f0;
        c.accent = 0x3d7ec8;
        c.accentText = 0xffffff;
        c.hover = 0x474747;
        c.pressed = 0x2a2a2a;
        c.caption = 0x1f1f1f;
        c.captionText = 0xe6e6e6;
        c.menuBg = 0x303030;
        c.menuHover = 0x3d7ec8;
    } else {
        c.bg = 0xf0f0f0;
        c.panel = 0xe4e4e4;
        c.text = 0x202020;
        c.textDim = 0x707070;
        c.border = 0xa0a0a0;
        c.field = 0xffffff;
        c.fieldText = 0x000000;
        c.accent = 0x2f6fb8;
        c.accentText = 0xffffff;
        c.hover = 0xdcdcdc;
        c.pressed = 0xc8c8c8;
        c.caption = 0xdadada;
        c.captionText = 0x202020;
        c.menuBg = 0xf6f6f6;
        c.menuHover = 0x2f6fb8;
    }
    return c;
}

void init(xw::Display *d, double scale, bool dark) {
    g_ctx.disp = d;
    g_ctx.scale = scale;
    g_ctx.fontPx = (int)(13 * scale + 0.5);
    g_ctx.meas.setFamilies("DejaVu Sans", "DejaVu Sans Mono");
    g_ctx.c = UiColors::forTheme(dark);
    g_ctx.ready = true;
}
void setDark(bool dark) { g_ctx.c = UiColors::forTheme(dark); }

// ------------------------------------------------------------------ text ----
std::wstring W(const std::string &s) {
    std::wstring o;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        int n;
        if (c < 0x80) cp = c, n = 1;
        else if ((c >> 5) == 6) cp = c & 31, n = 2;
        else if ((c >> 4) == 14) cp = c & 15, n = 3;
        else if ((c >> 3) == 30) cp = c & 7, n = 4;
        else cp = 0xFFFD, n = 1;
        for (int k = 1; k < n; k++) cp = (cp << 6) | (i + (size_t)k < s.size() ? ((unsigned char)s[i + (size_t)k] & 63) : 0);
        i += (size_t)n;
        o.push_back((wchar_t)cp);
    }
    return o;
}
std::string U(const std::wstring &w) {
    std::string o;
    for (size_t i = 0; i < w.size(); i++) {
        uint32_t c = (uint32_t)w[i];
        if (c < 0x80) o.push_back((char)c);
        else if (c < 0x800) {
            o.push_back((char)(0xC0 | (c >> 6)));
            o.push_back((char)(0x80 | (c & 63)));
        } else if (c < 0x10000) {
            o.push_back((char)(0xE0 | (c >> 12)));
            o.push_back((char)(0x80 | ((c >> 6) & 63)));
            o.push_back((char)(0x80 | (c & 63)));
        } else {
            o.push_back((char)(0xF0 | (c >> 18)));
            o.push_back((char)(0x80 | ((c >> 12) & 63)));
            o.push_back((char)(0x80 | ((c >> 6) & 63)));
            o.push_back((char)(0x80 | (c & 63)));
        }
    }
    return o;
}

static FontSpec uiFont(bool bold) {
    FontSpec f;
    f.px = g_ctx.fontPx;
    f.flags = bold ? F_BOLD : 0;
    return f;
}
int textWidth(const std::wstring &s, bool bold) { return s.empty() ? 0 : g_ctx.meas.textWidth(uiFont(bold), s.data(), (int)s.size()); }
int fontAscent() { return g_ctx.meas.metrics(uiFont(false)).ascent; }
int fontHeight() {
    FontMetrics m = g_ctx.meas.metrics(uiFont(false));
    return m.ascent + m.descent;
}
int drawStr(const std::wstring &s, int x, int baseline, Color c, bool bold) {
    if (s.empty()) return 0;
    return drawText(*g_ctx.cv, g_ctx.meas, uiFont(bold), s.data(), (int)s.size(), x, baseline, c);
}

std::vector<std::wstring> wrapText(const std::string &text, int maxW, bool bold) {
    std::vector<std::wstring> lines;
    std::wstring all = W(text);
    size_t i = 0;
    while (i <= all.size()) {
        size_t e = all.find(L'\n', i);
        if (e == std::wstring::npos) e = all.size();
        std::wstring para = all.substr(i, e - i);
        if (para.empty()) lines.push_back(L"");
        std::wstring cur;
        size_t p = 0;
        while (p < para.size()) {
            size_t q = para.find(L' ', p);
            if (q == std::wstring::npos) q = para.size();
            std::wstring word = para.substr(p, q - p);
            std::wstring trial = cur.empty() ? word : cur + L" " + word;
            if (!cur.empty() && textWidth(trial, bold) > maxW) {
                lines.push_back(cur);
                cur = word;
            } else {
                cur = trial;
            }
            // break words that are wider than the box
            while (textWidth(cur, bold) > maxW && cur.size() > 1) {
                size_t k = cur.size();
                while (k > 1 && textWidth(cur.substr(0, k), bold) > maxW) k--;
                lines.push_back(cur.substr(0, k));
                cur = cur.substr(k);
            }
            p = q + 1;
        }
        if (!cur.empty()) lines.push_back(cur);
        i = e + 1;
    }
    return lines;
}

void drawCheckMark(Canvas &cv, int x, int y, int s, Color c) {
    // two thick strokes: (0.2,0.55)->(0.42,0.78)->(0.82,0.25)
    auto line = [&](double x0, double y0, double x1, double y1) {
        int steps = (int)(std::max(std::abs(x1 - x0), std::abs(y1 - y0)) * 2) + 1;
        for (int i = 0; i <= steps; i++) {
            double t = (double)i / steps;
            int px = (int)(x0 + (x1 - x0) * t), py = (int)(y0 + (y1 - y0) * t);
            int th = std::max(1, s / 8);
            fillRect(cv, px, py, th + 1, th + 1, c);
        }
    };
    line(x + s * 0.2, y + s * 0.55, x + s * 0.42, y + s * 0.78);
    line(x + s * 0.42, y + s * 0.78, x + s * 0.82, y + s * 0.22);
}

// ---------------------------------------------------------------- widgets ---
void Label::paint(bool) {
    UiColors &c = g_ctx.c;
    Color col = useColor ? color : (dim ? c.textDim : (enabled ? c.text : c.textDim));
    int asc = fontAscent(), lh = fontHeight() + S(2);
    if (wrapW > 0) {
        std::vector<std::wstring> ls = wrapText(text, wrapW, bold);
        for (size_t i = 0; i < ls.size(); i++) drawStr(ls[i], r.x, r.y + asc + (int)i * lh, col, bold);
    } else {
        drawStr(W(text), r.x, r.y + (r.h - fontHeight()) / 2 + asc, col, bold);
    }
}

void GroupBox::paint(bool) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    int ty = r.y + fontHeight() / 2;
    strokeRoundRect(cv, r.x + 0.5, ty + 0.5, r.x + r.w - 0.5, r.y + r.h - 0.5, S(3), 1.0, c.border);
    std::wstring t = W(title);
    int tw = textWidth(t);
    fillRect(cv, r.x + S(8), r.y, tw + S(8), fontHeight() + 1, c.bg);
    drawStr(t, r.x + S(12), r.y + fontAscent(), c.text);
}

void Button::paint(bool focused) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    Color bg = !enabled ? c.panel : (pressed ? c.pressed : (hover ? c.hover : c.panel));
    if (isDefault && enabled) bg = pressed ? mixColor(c.accent, 0, 60) : (hover ? mixColor(c.accent, 0xffffff, 30) : c.accent);
    fillRoundRect(cv, r.x, r.y, r.x + r.w, r.y + r.h, S(3), bg);
    strokeRoundRect(cv, r.x + 0.5, r.y + 0.5, r.x + r.w - 0.5, r.y + r.h - 0.5, S(3), 1.0, focused ? c.accent : c.border);
    std::wstring t = W(label);
    int tw = textWidth(t);
    Color tc = !enabled ? c.textDim : (isDefault ? c.accentText : c.text);
    drawStr(t, r.x + (r.w - tw) / 2, r.y + (r.h - fontHeight()) / 2 + fontAscent(), tc);
    if (focused) frameRect(cv, r.x + S(3), r.y + S(3), r.w - S(6), r.h - S(6), mixColor(bg, tc, 90));
}
bool Button::mouse(int type, int x, int y, int button, int) {
    if (button != 1 && type != 2) return false;
    bool in = r.contains(x, y);
    if (type == 0 && in) {
        pressed = true;
        return true;
    }
    if (type == 1) {
        bool was = pressed;
        pressed = false;
        if (was && in && enabled && onClick) onClick();
        return true;
    }
    return false;
}
bool Button::key(const xw::Event &e) {
    if (e.keysym == ' ' || e.keysym == xw::KS_Return || e.keysym == xw::KS_KP_Enter) {
        if (enabled && onClick) onClick();
        return true;
    }
    return false;
}

static void drawBox(Canvas &cv, int x, int y, int s, bool radio, bool on, bool focused, bool enabled) {
    UiColors &c = g_ctx.c;
    Color border = focused ? c.accent : c.border;
    if (radio) {
        fillEllipse(cv, x + s / 2.0, y + s / 2.0, s / 2.0, s / 2.0, c.field);
        strokeEllipse(cv, x + s / 2.0, y + s / 2.0, s / 2.0 - 0.5, s / 2.0 - 0.5, border);
        if (on) fillEllipse(cv, x + s / 2.0, y + s / 2.0, s / 4.0, s / 4.0, enabled ? c.accent : c.textDim);
    } else {
        fillRect(cv, x, y, s, s, c.field);
        frameRect(cv, x, y, s, s, border);
        if (on) drawCheckMark(cv, x + 1, y + 1, s - 2, enabled ? c.fieldText : c.textDim);
    }
}

void Checkbox::paint(bool focused) {
    UiColors &c = g_ctx.c;
    int s = S(14), y = r.y + (r.h - s) / 2;
    drawBox(*g_ctx.cv, r.x, y, s, false, checked, focused, enabled);
    drawStr(W(label), r.x + s + S(7), r.y + (r.h - fontHeight()) / 2 + fontAscent(), enabled ? c.text : c.textDim);
}
void Checkbox::toggle() {
    if (!enabled) return;
    checked = !checked;
    if (onChange) onChange(checked);
}
bool Checkbox::mouse(int type, int x, int y, int button, int) {
    if (button != 1) return false;
    if (type == 0 && r.contains(x, y)) {
        pressed = true;
        return true;
    }
    if (type == 1) {
        bool was = pressed;
        pressed = false;
        if (was && r.contains(x, y)) toggle();
        return true;
    }
    return false;
}
bool Checkbox::key(const xw::Event &e) {
    if (e.keysym == ' ') {
        toggle();
        return true;
    }
    return false;
}

void Radio::paint(bool focused) {
    UiColors &c = g_ctx.c;
    int s = S(14), y = r.y + (r.h - s) / 2;
    drawBox(*g_ctx.cv, r.x, y, s, true, selected, focused, enabled);
    drawStr(W(label), r.x + s + S(7), r.y + (r.h - fontHeight()) / 2 + fontAscent(), enabled ? c.text : c.textDim);
}
void Radio::choose() {
    if (!enabled) return;
    for (size_t i = 0; i < group.size(); i++) group[i]->selected = (group[i] == this);
    if (onSelect) onSelect();
}
bool Radio::mouse(int type, int x, int y, int button, int) {
    if (button != 1) return false;
    if (type == 0 && r.contains(x, y)) {
        pressed = true;
        return true;
    }
    if (type == 1) {
        bool was = pressed;
        pressed = false;
        if (was && r.contains(x, y)) choose();
        return true;
    }
    return false;
}
bool Radio::key(const xw::Event &e) {
    if (e.keysym == ' ') {
        choose();
        return true;
    }
    return false;
}

// ----------------------------------------------------------- text field -----
TextField::~TextField() {
    if (g_pasteTarget == this) g_pasteTarget = NULL;
}

void TextField::onFocus(bool f) {
    focused = f;
    touchInput();
}

void TextField::setText(const std::wstring &t, bool sel) {
    text = t;
    caret = anchor = text.size();
    scrollX = 0;
    if (sel) selectAll();
}
void TextField::selectAll() {
    anchor = 0;
    caret = text.size();
}
void TextField::deleteSelection() {
    if (caret == anchor) return;
    size_t a = std::min(caret, anchor), b = std::max(caret, anchor);
    text.erase(a, b - a);
    caret = anchor = a;
}
void TextField::insert(const std::wstring &s) {
    std::wstring t;
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t ch = s[i];
        if (ch == L'\n' || ch == L'\r' || ch == L'\t') ch = L' ';
        if (ch < 32) continue;
        if (digitsOnly && !(ch >= L'0' && ch <= L'9')) continue;
        t.push_back(ch);
    }
    deleteSelection();
    text.insert(caret, t);
    caret = anchor = caret + t.size();
    if (onChange) onChange();
}
void TextField::moveCaret(size_t pos, bool extend) {
    caret = std::min(pos, text.size());
    if (!extend) anchor = caret;
    touchInput();
}
size_t TextField::indexAt(int px) const {
    int x = r.x + S(5) - scrollX;
    size_t i = 0;
    while (i < text.size()) {
        int w = textWidth(text.substr(i, 1));
        if (px < x + w / 2) break;
        x += w;
        i++;
    }
    return i;
}

void TextField::paint(bool focused_) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    fillRect(cv, r.x, r.y, r.w, r.h, enabled ? c.field : c.panel);
    frameRect(cv, r.x, r.y, r.w, r.h, focused_ ? c.accent : c.border);
    int pad = S(5);
    // keep the caret in view
    int cx = textWidth(text.substr(0, caret));
    int inner = r.w - 2 * pad;
    if (cx - scrollX > inner - 2) scrollX = cx - inner + 2;
    if (cx - scrollX < 0) scrollX = cx;
    if (scrollX < 0) scrollX = 0;
    int sx0, sy0, sx1, sy1;
    sx0 = cv.cx0, sy0 = cv.cy0, sx1 = cv.cx1, sy1 = cv.cy1;
    cv.setClip(r.x + 1, r.y + 1, r.x + r.w - 1, r.y + r.h - 1);
    int base = r.y + (r.h - fontHeight()) / 2 + fontAscent();
    int tx = r.x + pad - scrollX;
    if (caret != anchor) {
        size_t a = std::min(caret, anchor), b = std::max(caret, anchor);
        int x0 = tx + textWidth(text.substr(0, a)), x1 = tx + textWidth(text.substr(0, b));
        fillRect(cv, x0, r.y + S(3), x1 - x0, r.h - S(6), c.accent);
        drawStr(text.substr(0, a), tx, base, c.fieldText);
        drawStr(text.substr(a, b - a), x0, base, c.accentText);
        drawStr(text.substr(b), x1, base, c.fieldText);
    } else {
        drawStr(text, tx, base, enabled ? c.fieldText : c.textDim);
    }
    if (focused_ && caretVisible() && caret == anchor) fillRect(cv, tx + cx, r.y + S(3), 1, r.h - S(6), c.fieldText);
    cv.cx0 = sx0, cv.cy0 = sy0, cv.cx1 = sx1, cv.cy1 = sy1;
}

bool TextField::mouse(int type, int x, int y, int button, int clicks) {
    if (button != 1 && type != 2) return false;
    if (type == 0 && r.contains(x, y)) {
        if (clicks >= 2) {
            // select the word / everything
            if (clicks >= 3) selectAll();
            else {
                size_t i = indexAt(x), a = i, b = i;
                while (a > 0 && text[a - 1] != L' ') a--;
                while (b < text.size() && text[b] != L' ') b++;
                anchor = a;
                caret = b;
            }
            dragging_ = false;
        } else {
            moveCaret(indexAt(x), false);
            dragging_ = true;
        }
        return true;
    }
    if (type == 2 && dragging_) {
        moveCaret(indexAt(x), true);
        return true;
    }
    if (type == 1) {
        dragging_ = false;
        return true;
    }
    return false;
}

bool TextField::key(const xw::Event &e) {
    touchInput();
    bool ctrl = (e.state & xw::MOD_CTRL) != 0, shift = (e.state & xw::MOD_SHIFT) != 0;
    if (ctrl) {
        uint32_t k = e.keysym;
        if (k >= 'A' && k <= 'Z') k += 32;
        if (k == 'a') {
            selectAll();
            return true;
        }
        if ((k == 'c' || k == 'x') && caret != anchor) {
            size_t a = std::min(caret, anchor), b = std::max(caret, anchor);
            g_ctx.disp->setClipboard(U(text.substr(a, b - a)));
            if (k == 'x') {
                deleteSelection();
                if (onChange) onChange();
            }
            return true;
        }
        if (k == 'v') {
            g_pasteTarget = this;
            g_ctx.disp->requestPaste(false);
            return true;
        }
        if (e.keysym == xw::KS_Left || e.keysym == xw::KS_Right) {
            size_t p = caret;
            if (e.keysym == xw::KS_Left) {
                while (p > 0 && text[p - 1] == L' ') p--;
                while (p > 0 && text[p - 1] != L' ') p--;
            } else {
                while (p < text.size() && text[p] == L' ') p++;
                while (p < text.size() && text[p] != L' ') p++;
            }
            moveCaret(p, shift);
            return true;
        }
        return false;
    }
    switch (e.keysym) {
        case xw::KS_Left:
            if (caret != anchor && !shift) moveCaret(std::min(caret, anchor), false);
            else moveCaret(caret > 0 ? caret - 1 : 0, shift);
            return true;
        case xw::KS_Right:
            if (caret != anchor && !shift) moveCaret(std::max(caret, anchor), false);
            else moveCaret(caret + 1, shift);
            return true;
        case xw::KS_Home:
            moveCaret(0, shift);
            return true;
        case xw::KS_End:
            moveCaret(text.size(), shift);
            return true;
        case xw::KS_BackSpace:
            if (caret != anchor) deleteSelection();
            else if (caret > 0) {
                text.erase(caret - 1, 1);
                caret = anchor = caret - 1;
            } else return true;
            if (onChange) onChange();
            return true;
        case xw::KS_Delete:
            if (caret != anchor) deleteSelection();
            else if (caret < text.size()) text.erase(caret, 1);
            else return true;
            if (onChange) onChange();
            return true;
        case xw::KS_Return:
        case xw::KS_KP_Enter:
            if (onEnter) {
                onEnter();
                return true;
            }
            return false;
        default:
            break;
    }
    if (e.ch >= 32 && e.ch != 127) {
        insert(std::wstring(1, (wchar_t)e.ch));
        return true;
    }
    return false;
}

// -------------------------------------------------------------- spinner -----
Spinner::Spinner() {
    focusable = true;
    field.digitsOnly = true;
    field.onChange = [this]() {
        int v = field.text.empty() ? minV : atoi(U(field.text).c_str());
        value = std::max(minV, std::min(maxV, v));
        if (onChange) onChange(value);
    };
}
void Spinner::layoutInner() {
    int bw = S(18);
    field.r = Rect{r.x, r.y, r.w - bw, r.h};
}
void Spinner::setValue(int v, bool notify) {
    v = std::max(minV, std::min(maxV, v));
    value = v;
    field.setText(W(std::to_string(v)));
    if (notify && onChange) onChange(v);
}
void Spinner::onFocus(bool f) {
    field.onFocus(f);
    if (!f) field.setText(W(std::to_string(value)));
}
void Spinner::paint(bool focused) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    layoutInner();
    field.enabled = enabled;
    field.paint(focused);
    int bw = S(18), bx = r.x + r.w - bw;
    for (int i = 0; i < 2; i++) {
        int by = r.y + i * (r.h / 2), bh = i == 0 ? r.h / 2 : r.h - r.h / 2;
        fillRect(cv, bx, by, bw, bh, hover && holdDir == (i == 0 ? 1 : -1) ? c.pressed : c.panel);
        frameRect(cv, bx, by, bw, bh, c.border);
        int cx = bx + bw / 2, cy = by + bh / 2, a = S(3);
        for (int k = 0; k <= a; k++) {
            int yy = i == 0 ? cy - a / 2 + k : cy + a / 2 - k;
            fillRect(cv, cx - k, yy, 2 * k + 1, 1, enabled ? c.text : c.textDim);
        }
    }
}
bool Spinner::mouse(int type, int x, int y, int button, int clicks) {
    layoutInner();
    int bw = S(18), bx = r.x + r.w - bw;
    if (type == 0 && button == 1 && x >= bx && r.contains(x, y)) {
        int dir = y < r.y + r.h / 2 ? 1 : -1;
        holdDir = dir;
        setValue(value + dir * step, true);
        return true;
    }
    if (type == 1) holdDir = 0;
    return field.mouse(type, x, y, button, clicks);
}
bool Spinner::key(const xw::Event &e) {
    if (e.keysym == xw::KS_Up) {
        setValue(value + step, true);
        return true;
    }
    if (e.keysym == xw::KS_Down) {
        setValue(value - step, true);
        return true;
    }
    return field.key(e);
}
bool Spinner::wheel(int dy) {
    setValue(value - dy * step, true);
    return true;
}

// -------------------------------------------------------------- list box ----
int ListBox::rowH() const { return fontHeight() + S(5); }
int ListBox::visibleRows() const { return std::max(1, (r.h - 2) / rowH()); }
void ListBox::ensureVisible() {
    int v = visibleRows();
    if (selected < top) top = selected;
    if (selected >= top + v) top = selected - v + 1;
    int maxTop = std::max(0, (int)items.size() - v);
    top = std::max(0, std::min(top, maxTop));
}
void ListBox::select(int i, bool notify) {
    if (items.empty()) {
        selected = -1;
        return;
    }
    i = std::max(0, std::min((int)items.size() - 1, i));
    bool changed = i != selected;
    selected = i;
    ensureVisible();
    if (changed && notify && onSelect) onSelect();
}
void ListBox::paint(bool focused) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    fillRect(cv, r.x, r.y, r.w, r.h, c.field);
    int rh = rowH(), v = visibleRows();
    int maxTop = std::max(0, (int)items.size() - v);
    top = std::max(0, std::min(top, maxTop));
    bool bar = (int)items.size() > v;
    int barW = bar ? S(10) : 0;
    int sx0 = cv.cx0, sy0 = cv.cy0, sx1 = cv.cx1, sy1 = cv.cy1;
    cv.setClip(r.x + 1, r.y + 1, r.x + r.w - 1, r.y + r.h - 1);
    for (int i = top; i < (int)items.size() && i < top + v + 1; i++) {
        int y = r.y + 1 + (i - top) * rh;
        bool sel = i == selected;
        if (sel) fillRect(cv, r.x + 1, y, r.w - 2 - barW, rh, focused ? c.accent : c.border);
        Color tc = sel ? c.accentText : (items[(size_t)i].dim ? c.textDim : c.fieldText);
        drawStr(W(items[(size_t)i].text), r.x + S(6), y + (rh - fontHeight()) / 2 + fontAscent(), tc, items[(size_t)i].dir);
    }
    cv.cx0 = sx0, cv.cy0 = sy0, cv.cx1 = sx1, cv.cy1 = sy1;
    if (bar) {
        int tx = r.x + r.w - barW - 1, th = r.h - 2;
        fillRect(cv, tx, r.y + 1, barW, th, c.panel);
        int thumbH = std::max(S(20), th * v / (int)items.size());
        int ty = r.y + 1 + (maxTop ? (th - thumbH) * top / maxTop : 0);
        fillRoundRect(cv, tx + 1, ty, tx + barW - 1, ty + thumbH, S(3), dragBar_ ? c.accent : c.border);
    }
    frameRect(cv, r.x, r.y, r.w, r.h, focused ? c.accent : c.border);
}
bool ListBox::mouse(int type, int x, int y, int button, int clicks) {
    int rh = rowH(), v = visibleRows();
    bool bar = (int)items.size() > v;
    int barW = bar ? S(10) : 0;
    int maxTop = std::max(0, (int)items.size() - v);
    if (type == 0 && button == 1 && r.contains(x, y)) {
        if (bar && x >= r.x + r.w - barW - 1) {
            int th = r.h - 2, thumbH = std::max(S(20), th * v / (int)items.size());
            int ty = r.y + 1 + (maxTop ? (th - thumbH) * top / maxTop : 0);
            if (y >= ty && y < ty + thumbH) barGrab_ = y - ty;
            else {
                barGrab_ = thumbH / 2;
                top = maxTop ? (y - r.y - 1 - barGrab_) * maxTop / std::max(1, th - thumbH) : 0;
                top = std::max(0, std::min(maxTop, top));
            }
            dragBar_ = true;
            return true;
        }
        int i = top + (y - r.y - 1) / rh;
        if (i >= 0 && i < (int)items.size()) {
            select(i, true);
            if (clicks >= 2 && onActivate) onActivate();
        }
        return true;
    }
    if (type == 2 && dragBar_) {
        int th = r.h - 2, thumbH = std::max(S(20), th * v / (int)items.size());
        top = (y - r.y - 1 - barGrab_) * maxTop / std::max(1, th - thumbH);
        top = std::max(0, std::min(maxTop, top));
        return true;
    }
    if (type == 1) {
        dragBar_ = false;
        return true;
    }
    return false;
}
bool ListBox::wheel(int dy) {
    int maxTop = std::max(0, (int)items.size() - visibleRows());
    top = std::max(0, std::min(maxTop, top + dy * 3));
    return true;
}
bool ListBox::key(const xw::Event &e) {
    int v = visibleRows();
    switch (e.keysym) {
        case xw::KS_Up: select(selected - 1); return true;
        case xw::KS_Down: select(selected < 0 ? 0 : selected + 1); return true;
        case xw::KS_PageUp: select(selected - v); return true;
        case xw::KS_PageDown: select(selected + v); return true;
        case xw::KS_Home: select(0); return true;
        case xw::KS_End: select((int)items.size() - 1); return true;
        case xw::KS_Return:
        case xw::KS_KP_Enter:
            if (onActivate) {
                onActivate();
                return true;
            }
            return false;
        case xw::KS_BackSpace:
            if (onBack) {
                onBack();
                return true;
            }
            return false;
        default: break;
    }
    if (e.ch > 32 && !(e.state & (xw::MOD_CTRL | xw::MOD_ALT))) {  // type-ahead
        long long now = nowMs();
        if (now - typedAt_ > 1000) typed_.clear();
        typedAt_ = now;
        typed_.push_back((wchar_t)e.ch);
        auto lower = [](std::wstring s) {
            for (size_t i = 0; i < s.size(); i++)
                if (s[i] < 128) s[i] = (wchar_t)tolower((int)s[i]);
            return s;
        };
        std::wstring want = lower(typed_);
        for (size_t i = 0; i < items.size(); i++) {
            std::wstring n = lower(W(items[i].text));
            if (n.compare(0, want.size(), want) == 0 && items[i].text != "..") {
                select((int)i);
                break;
            }
        }
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- slider ----
void Slider::paint(bool focused) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    int ty = r.y + r.h / 2, th = S(6);
    fillRoundRect(cv, r.x, ty - th / 2, r.x + r.w, ty + th / 2 + 1, th / 2.0, trackColor ? trackColor : c.border);
    int hw = S(10);
    int hx = r.x + (r.w - hw) * value / std::max(1, maxV);
    fillRoundRect(cv, hx, r.y + S(2), hx + hw, r.y + r.h - S(2), S(3), pressed ? c.accent : c.panel);
    strokeRoundRect(cv, hx + 0.5, r.y + S(2) + 0.5, hx + hw - 0.5, r.y + r.h - S(2) - 0.5, S(3), 1.0, focused ? c.accent : c.text);
}
void Slider::setFromX(int x) {
    int hw = S(10);
    int v = (x - r.x - hw / 2) * maxV / std::max(1, r.w - hw);
    v = std::max(0, std::min(maxV, v));
    if (v != value) {
        value = v;
        if (onChange) onChange(v);
    }
}
bool Slider::mouse(int type, int x, int y, int button, int) {
    if (type == 0 && button == 1 && r.contains(x, y)) {
        pressed = true;
        setFromX(x);
        return true;
    }
    if (type == 2 && pressed) {
        setFromX(x);
        return true;
    }
    if (type == 1) {
        pressed = false;
        return true;
    }
    return false;
}
bool Slider::key(const xw::Event &e) {
    int d = 0;
    if (e.keysym == xw::KS_Left || e.keysym == xw::KS_Down) d = -1;
    else if (e.keysym == xw::KS_Right || e.keysym == xw::KS_Up) d = 1;
    else if (e.keysym == xw::KS_PageUp) d = 16;
    else if (e.keysym == xw::KS_PageDown) d = -16;
    else return false;
    int v = std::max(0, std::min(maxV, value + d));
    if (v != value) {
        value = v;
        if (onChange) onChange(v);
    }
    return true;
}

void Swatch::paint(bool focused) {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    fillRect(cv, r.x, r.y, r.w, r.h, color);
    frameRect(cv, r.x, r.y, r.w, r.h, focused ? c.accent : c.border);
    if (focused) frameRect(cv, r.x + 1, r.y + 1, r.w - 2, r.h - 2, c.accent);
}
bool Swatch::mouse(int type, int x, int y, int button, int) {
    if (button != 1) return false;
    if (type == 0 && r.contains(x, y)) {
        pressed = true;
        return true;
    }
    if (type == 1) {
        bool was = pressed;
        pressed = false;
        if (was && r.contains(x, y) && onClick) onClick();
        return true;
    }
    return false;
}
bool Swatch::key(const xw::Event &e) {
    if (e.keysym == ' ' || e.keysym == xw::KS_Return) {
        if (onClick) onClick();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- dialog ----
int Dialog::titleH() const { return fontHeight() + S(12); }

void Dialog::layout(int Wd, int Ht) {
    int pad = S(14);
    frameW = cw + 2 * pad;
    frameH = ch + 2 * pad + titleH();
    frameX = std::max(0, (Wd - frameW) / 2);
    frameY = std::max(0, (Ht - frameH) / 3);
    if (frameH > Ht) frameY = 0;
    int ox = frameX + pad, oy = frameY + titleH() + pad;
    for (size_t i = 0; i < widgets.size(); i++) {
        Widget *w = widgets[i].get();
        w->r = Rect{ox + w->rel.x, oy + w->rel.y, w->rel.w, w->rel.h};
    }
}

void Dialog::setFocus(Widget *w) {
    if (focus == w) return;
    if (focus) focus->onFocus(false);
    focus = w;
    if (focus) focus->onFocus(true);
}

void Dialog::paint() {
    UiColors &c = g_ctx.c;
    Canvas &cv = *g_ctx.cv;
    layout(cv.w, cv.h);
    if (dim) blendRect(cv, 0, 0, cv.w, cv.h, 0x000000, 110);
    int sh = S(4);
    blendRect(cv, frameX + sh, frameY + sh, frameW, frameH, 0x000000, 70);
    fillRect(cv, frameX, frameY, frameW, frameH, c.bg);
    fillRect(cv, frameX, frameY, frameW, titleH(), c.caption);
    drawStr(W(title), frameX + S(10), frameY + (titleH() - fontHeight()) / 2 + fontAscent(), c.captionText, true);
    frameRect(cv, frameX, frameY, frameW, frameH, c.border);
    if (!focus) {
        for (size_t i = 0; i < widgets.size(); i++)
            if (widgets[i]->focusable && widgets[i]->visible && widgets[i]->enabled) {
                setFocus(widgets[i].get());
                break;
            }
    }
    for (size_t i = 0; i < widgets.size(); i++) {
        Widget *w = widgets[i].get();
        if (w->visible) w->paint(w == focus);
    }
}

void Dialog::event(const xw::Event &e, int clicks) {
    touchInput();
    auto hit = [&](int x, int y) -> Widget * {
        for (size_t i = widgets.size(); i-- > 0;) {
            Widget *w = widgets[i].get();
            if (w->visible && w->enabled && w->r.contains(x, y) && (w->focusable || dynamic_cast<Label *>(w) == NULL)) {
                if (dynamic_cast<GroupBox *>(w)) continue;
                return w;
            }
        }
        return NULL;
    };
    switch (e.type) {
        case xw::EV_BUTTON_DOWN: {
            Widget *w = hit(e.x, e.y);
            if (w && w->focusable) setFocus(w);
            if (w) {
                capture = w;
                w->mouse(0, e.x, e.y, e.button, clicks);
            }
            break;
        }
        case xw::EV_BUTTON_UP:
            if (capture) {
                Widget *w = capture;
                capture = NULL;
                w->mouse(1, e.x, e.y, e.button, 1);
            }
            break;
        case xw::EV_MOTION: {
            Widget *under = hit(e.x, e.y);
            for (size_t i = 0; i < widgets.size(); i++) widgets[i]->hover = widgets[i].get() == under;
            if (capture) capture->mouse(2, e.x, e.y, 1, 1);
            break;
        }
        case xw::EV_WHEEL: {
            Widget *w = hit(e.x, e.y);
            if (!w) w = focus;
            if (w) w->wheel(e.dy);
            break;
        }
        case xw::EV_KEY: {
            if (e.keysym == xw::KS_Escape) {
                if (onCancel) onCancel();
                else close();
                return;
            }
            if (e.keysym == xw::KS_Tab) {
                std::vector<Widget *> order;
                for (size_t i = 0; i < widgets.size(); i++)
                    if (widgets[i]->focusable && widgets[i]->visible && widgets[i]->enabled) order.push_back(widgets[i].get());
                if (order.empty()) return;
                size_t cur = 0;
                for (size_t i = 0; i < order.size(); i++)
                    if (order[i] == focus) cur = i;
                bool back = (e.state & xw::MOD_SHIFT) != 0;
                cur = back ? (cur + order.size() - 1) % order.size() : (cur + 1) % order.size();
                setFocus(order[cur]);
                return;
            }
            bool handled = focus && focus->key(e);
            if (!handled && (e.keysym == xw::KS_Return || e.keysym == xw::KS_KP_Enter) && defaultBtn && defaultBtn->enabled && defaultBtn->onClick)
                defaultBtn->onClick();
            break;
        }
        default: break;
    }
}

// -------------------------------------------------------------- message -----
std::unique_ptr<Dialog> makeMessage(const std::string &title, const std::string &text) {
    std::unique_ptr<Dialog> d(new Dialog());
    d->title = title;
    d->cw = S(450);
    std::vector<std::wstring> ls = wrapText(text, d->cw);
    int lh = fontHeight() + S(2);
    int th = (int)ls.size() * lh;
    Label *l = d->add<Label>(0, 0, d->cw, th);
    l->text = text;
    l->wrapW = d->cw;
    int by = th + S(16);
    Button *ok = d->add<Button>(d->cw - S(84), by, S(84), S(28));
    ok->label = "OK";
    ok->isDefault = true;
    Dialog *dp = d.get();
    ok->onClick = [dp]() { dp->close(); };
    d->defaultBtn = ok;
    d->ch = by + S(28);
    return d;
}

}  // namespace ui
