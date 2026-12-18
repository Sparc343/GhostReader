// x11.h - a minimal X11 client that speaks the X protocol directly over the socket.
//
// No libX11, no libxcb: GhostReader needs nothing but the C library and a running X server
// (Wayland desktops provide one through XWayland).
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace xw {

enum EventType {
    EV_NONE = 0,
    EV_KEY,        // key pressed: keysym, ch (Unicode or 0), state
    EV_BUTTON_DOWN,  // button 1..3, x, y, state
    EV_BUTTON_UP,
    EV_WHEEL,      // dx, dy = -1/0/1 (positive dy = scroll down), state
    EV_MOTION,     // x, y, state
    EV_LEAVE,
    EV_FOCUS_IN,
    EV_FOCUS_OUT,
    EV_EXPOSE,     // the window needs repainting
    EV_RESIZE,     // w, h = new window size
    EV_CLOSE,      // the window manager asked us to close
    EV_PASTE,      // text = clipboard contents (answer to requestPaste)
    EV_DROP,       // text = dropped files as a text/uri-list or plain text
    EV_WMSTATE,    // fullscreen / maximized changed
    EV_BACK,       // mouse side button 8
    EV_FORWARD     // mouse side button 9
};

enum {
    MOD_SHIFT = 1, MOD_LOCK = 2, MOD_CTRL = 4, MOD_ALT = 8, MOD_NUM = 16, MOD_SUPER = 64, MOD_ALTGR = 128,
    BTN1 = 256, BTN2 = 512, BTN3 = 1024
};

struct Event {
    int type = EV_NONE;
    int x = 0, y = 0, w = 0, h = 0, dx = 0, dy = 0;
    int state = 0;
    int button = 0;
    uint32_t keysym = 0;
    uint32_t ch = 0;
    std::string text;
};

// A few keysyms the application cares about.
enum {
    KS_BackSpace = 0xff08, KS_Tab = 0xff09, KS_Return = 0xff0d, KS_Escape = 0xff1b, KS_Delete = 0xffff,
    KS_Home = 0xff50, KS_Left = 0xff51, KS_Up = 0xff52, KS_Right = 0xff53, KS_Down = 0xff54,
    KS_PageUp = 0xff55, KS_PageDown = 0xff56, KS_End = 0xff57, KS_KP_Enter = 0xff8d, KS_ISO_Left_Tab = 0xfe20,
    KS_F1 = 0xffbe, KS_F3 = 0xffc0, KS_F4 = 0xffc1, KS_F5 = 0xffc2, KS_F10 = 0xffc7, KS_F11 = 0xffc8,
    KS_KP_Add = 0xffab, KS_KP_Subtract = 0xffad, KS_KP_0 = 0xffb0
};

enum CursorKind { CUR_ARROW = 0, CUR_HAND, CUR_TEXT };

class Display {
public:
    ~Display();
    // Connects to $DISPLAY.  On failure returns false and fills `err`.
    bool open(std::string &err);
    int fd() const { return fd_; }

    bool createWindow(const std::string &title, int w, int h, int minW, int minH, bool maximized);
    void setTitle(const std::string &title);
    // ARGB icon images (width, height, w*h pixels 0xAARRGGBB).
    void setIcon(const std::vector<std::vector<uint32_t> > &images, const std::vector<std::pair<int, int> > &sizes);
    void mapWindow();

    int screenDpi() const { return dpi_; }
    int windowW() const { return winW_; }
    int windowH() const { return winH_; }
    bool fullscreen() const { return fullscreen_; }
    bool maximized() const { return maximized_; }
    void setFullscreen(bool on);

    // Copy pixels (0x00RRGGBB, stride in pixels) to the window.
    void present(const uint32_t *px, int stride, int x, int y, int w, int h);
    void setCursor(int kind);

    void setClipboard(const std::string &utf8);   // CLIPBOARD (Ctrl+C)
    void setPrimary(const std::string &utf8);     // PRIMARY (selected text, middle click)
    void requestPaste(bool primary);              // answer arrives as EV_PASTE

    // Read whatever the server sent and queue events; returns false if the connection is gone.
    bool pump();
    bool next(Event &ev);  // pops one queued event
    void flush();
    bool alive() const { return fd_ >= 0 && !dead_; }

private:
    struct Req;
    friend struct Req;
    bool connectSocket(const std::string &disp, std::string &err);
    bool authenticate(const std::string &disp, std::string &err);
    bool readExact(void *buf, size_t n);
    bool writeAll(const void *buf, size_t n);
    void send(const std::string &req);
    uint32_t newId();
    uint32_t atom(const char *name, bool create = true);
    bool readPacket(std::string &pkt);              // one 32-byte event/error or a whole reply
    bool waitReply(uint16_t seq, std::string &reply);
    void handlePacket(const std::string &pkt);
    void handleSelectionRequest(const std::string &pkt);
    void handleClient(const std::string &pkt);
    void handleSelectionNotify(const std::string &pkt);
    void handleProperty(const std::string &pkt);
    void loadKeymap();
    void keyEvent(const std::string &pkt);
    void changeProperty(uint32_t win, uint32_t prop, uint32_t type, int format, const void *data, size_t units, int mode = 0);
    bool getProperty(uint32_t win, uint32_t prop, uint32_t type, bool del, std::string &value, uint32_t &gotType, int &format);
    void sendClientMessage(uint32_t dest, uint32_t mask, uint32_t type, uint32_t win, const uint32_t data[5]);
    void updateWmState();
    void loadDpi();
    std::string readTextProperty(uint32_t win, uint32_t prop);
    void finishDrop(bool ok);

    int fd_ = -1;
    bool dead_ = false;
    bool keymapDirty_ = false;
    std::deque<std::string> deferred_;       // packets that arrived while waiting for a reply
    std::map<uint16_t, std::string> replies_;  // replies that arrived out of turn
    std::string wbuf_, rbuf_;
    uint16_t seq_ = 0;
    uint32_t idBase_ = 0, idMask_ = 0, idNext_ = 0, idShift_ = 0;
    uint32_t root_ = 0, rootVisual_ = 0, win_ = 0, gc_ = 0;
    int rootDepth_ = 24, bpp_ = 32, scanlinePad_ = 32, imageByteOrder_ = 0;
    uint32_t redMask_ = 0xFF0000, greenMask_ = 0xFF00, blueMask_ = 0xFF;
    int screenW_ = 0, screenH_ = 0, dpi_ = 96;
    size_t maxReq_ = 65535 * 4;
    int minKey_ = 8, maxKey_ = 255, perKey_ = 0;
    std::vector<uint32_t> keymap_;
    std::deque<Event> events_;
    int winW_ = 0, winH_ = 0;
    bool fullscreen_ = false, maximized_ = false;
    std::map<std::string, uint32_t> atoms_;
    uint32_t cursors_[3] = {0, 0, 0};
    int curCursor_ = -1;

    std::string clipText_, primaryText_;
    // paste in progress
    uint32_t pasteProp_ = 0;
    bool pasteIncr_ = false, pastePrimary_ = false, pasteTriedString_ = false;
    std::string pasteBuf_;
    // XDND
    uint32_t dndSource_ = 0;
    int dndVersion_ = 0;
    std::vector<uint32_t> dndTypes_;
    uint32_t dndTarget_ = 0;
    std::string xauth_;
};

}  // namespace xw
