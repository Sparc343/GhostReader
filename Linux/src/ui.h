// ui.h - a very small widget toolkit drawn with our own renderer (buttons, text fields, lists,
// check boxes, sliders, modal dialogs).  No GTK, no Qt: everything is painted into a Canvas.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "soft_render.h"
#include "x11.h"

namespace ui {

using mdr::Canvas;
using mdr::Color;

struct UiColors {
    Color bg, panel, text, textDim, border, field, fieldText, accent, accentText, hover, pressed, caption, captionText, menuBg, menuHover;
    static UiColors forTheme(bool dark);
};

struct Ctx {
    Canvas *cv = NULL;
    mdr::SoftMeasurer meas;
    double scale = 1.0;
    UiColors c;
    xw::Display *disp = NULL;
    int fontPx = 13;
    bool ready = false;
};
Ctx &ctx();
void init(xw::Display *d, double scale, bool dark);
void setDark(bool dark);

inline int S(int n) { return (int)(n * ctx().scale + (n >= 0 ? 0.5 : -0.5)); }
long long nowMs();

std::wstring W(const std::string &utf8);
std::string U(const std::wstring &w);

int textWidth(const std::wstring &s, bool bold = false);
int drawStr(const std::wstring &s, int x, int baseline, Color c, bool bold = false);
int fontAscent();
int fontHeight();
// Greedy word wrap of `text` (UTF-8, '\n' = new line) to `maxW` pixels.
std::vector<std::wstring> wrapText(const std::string &text, int maxW, bool bold = false);

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

class TextField;
extern TextField *g_pasteTarget;  // where the next EV_PASTE goes

class Widget {
public:
    Rect rel, r;  // rel = relative to the dialog's content origin; r = absolute (set by layout)
    bool enabled = true, visible = true, focusable = false;
    bool hover = false, pressed = false;
    virtual ~Widget() {}
    virtual void paint(bool focused) = 0;
    // type: 0 = down, 1 = up, 2 = move; x/y absolute
    virtual bool mouse(int type, int x, int y, int button, int clicks) {
        (void)type; (void)x; (void)y; (void)button; (void)clicks;
        return false;
    }
    virtual bool key(const xw::Event &e) {
        (void)e;
        return false;
    }
    virtual bool wheel(int dy) {
        (void)dy;
        return false;
    }
    virtual void onFocus(bool) {}
};

class Label : public Widget {
public:
    std::string text;
    bool bold = false;
    int wrapW = 0;  // 0 = single line
    Color color = 0;
    bool useColor = false, dim = false;
    void paint(bool) override;
};

class GroupBox : public Widget {
public:
    std::string title;
    void paint(bool) override;
};

class Button : public Widget {
public:
    std::string label;
    bool isDefault = false;
    std::function<void()> onClick;
    Button() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
};

class Checkbox : public Widget {
public:
    std::string label;
    bool checked = false;
    std::function<void(bool)> onChange;
    Checkbox() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    void toggle();
};

class Radio : public Widget {
public:
    std::string label;
    bool selected = false;
    std::vector<Radio *> group;  // includes this
    std::function<void()> onSelect;
    Radio() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    void choose();
};

class TextField : public Widget {
public:
    std::wstring text;
    size_t caret = 0, anchor = 0;
    int scrollX = 0;
    bool digitsOnly = false;
    std::function<void()> onChange;
    std::function<void()> onEnter;
    TextField() { focusable = true; }
    ~TextField();
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    void onFocus(bool f) override;
    void setText(const std::wstring &t, bool selectAll = false);
    void insert(const std::wstring &s);  // replaces the selection
    void selectAll();
    bool focused = false;

private:
    size_t indexAt(int px) const;
    void deleteSelection();
    void moveCaret(size_t pos, bool extend);
    bool dragging_ = false;
};

class Spinner : public Widget {
public:
    int value = 0, minV = 0, maxV = 100, step = 1;
    std::function<void(int)> onChange;
    TextField field;
    Spinner();
    void setValue(int v, bool notify);
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    bool wheel(int dy) override;
    void onFocus(bool f) override;
    void layoutInner();
    int holdDir = 0;
};

struct ListItem {
    std::string text;
    bool dir = false;
    bool dim = false;
};

class ListBox : public Widget {
public:
    std::vector<ListItem> items;
    int selected = -1;
    int top = 0;  // first visible row
    std::function<void()> onSelect;
    std::function<void()> onActivate;
    std::function<void()> onBack;  // Backspace
    ListBox() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    bool wheel(int dy) override;
    void select(int i, bool notify = true);
    void ensureVisible();
    int rowH() const;
    int visibleRows() const;

private:
    bool dragBar_ = false;
    int barGrab_ = 0;
    std::wstring typed_;
    long long typedAt_ = 0;
};

class Slider : public Widget {
public:
    int value = 0, maxV = 255;
    std::function<void(int)> onChange;
    Slider() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
    Color trackColor = 0;

private:
    void setFromX(int x);
};

class Swatch : public Widget {
public:
    Color color = 0;
    std::function<void()> onClick;
    Swatch() { focusable = true; }
    void paint(bool focused) override;
    bool mouse(int type, int x, int y, int button, int clicks) override;
    bool key(const xw::Event &e) override;
};

class Dialog {
public:
    std::string title;
    int cw = 300, ch = 200;  // content size in device pixels
    bool dim = true;
    bool finished = false;
    std::vector<std::unique_ptr<Widget>> widgets;
    Widget *focus = NULL;
    Widget *capture = NULL;
    Button *defaultBtn = NULL;
    std::function<void()> onCancel;  // Escape / the window's close request
    virtual ~Dialog() {}

    template <class T>
    T *add(int x, int y, int w, int h) {
        T *wd = new T();
        wd->rel.x = x;
        wd->rel.y = y;
        wd->rel.w = w;
        wd->rel.h = h;
        widgets.push_back(std::unique_ptr<Widget>(wd));
        return wd;
    }
    void layout(int W, int H);
    void paint();
    // clicks = 1/2/3 for button presses
    void event(const xw::Event &e, int clicks);
    void setFocus(Widget *w);
    virtual void tick() {}
    int frameX = 0, frameY = 0, frameW = 0, frameH = 0;
    int titleH() const;
    void close() { finished = true; }
};

// A word-wrapped text with an OK button.
std::unique_ptr<Dialog> makeMessage(const std::string &title, const std::string &text);

bool caretVisible();  // blinking caret phase
void drawCheckMark(Canvas &cv, int x, int y, int s, Color c);

}  // namespace ui
