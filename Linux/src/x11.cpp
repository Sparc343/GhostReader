#include "x11.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace xw {

namespace {

// ---- request writer (little-endian) ----
struct Out {
    std::string s;
    Out &u8(unsigned v) {
        s.push_back((char)v);
        return *this;
    }
    Out &u16(unsigned v) {
        s.push_back((char)(v & 255));
        s.push_back((char)((v >> 8) & 255));
        return *this;
    }
    Out &u32(uint32_t v) {
        for (int i = 0; i < 4; i++) s.push_back((char)((v >> (8 * i)) & 255));
        return *this;
    }
    Out &bytes(const void *p, size_t n) {
        s.append((const char *)p, n);
        return *this;
    }
    Out &pad4() {
        while (s.size() % 4) s.push_back(0);
        return *this;
    }
    // header: opcode, data byte, (length patched in by done())
    explicit Out(unsigned opcode = 0, unsigned data = 0) {
        u8(opcode).u8(data).u16(0);
    }
    const std::string &done() {
        pad4();
        size_t units = s.size() / 4;
        s[2] = (char)(units & 255);
        s[3] = (char)((units >> 8) & 255);
        return s;
    }
};

inline unsigned rd8(const std::string &p, size_t o) { return o < p.size() ? (unsigned char)p[o] : 0u; }
inline unsigned rd16(const std::string &p, size_t o) { return rd8(p, o) | (rd8(p, o + 1) << 8); }
inline uint32_t rd32(const std::string &p, size_t o) { return rd16(p, o) | ((uint32_t)rd16(p, o + 2) << 16); }
inline int rds16(const std::string &p, size_t o) { return (int16_t)rd16(p, o); }

bool debugOn() {
    static int d = -1;
    if (d < 0) d = getenv("GHOSTREADER_X11_DEBUG") ? 1 : 0;
    return d == 1;
}

uint32_t cyrillic(uint32_t ks) {
    static const wchar_t lower[] = L"юабцдефгхийклмнопярстужвьызшэщчъ";
    static const wchar_t upper[] = L"ЮАБЦДЕФГХИЙКЛМНОПЯРСТУЖВЬЫЗШЭЩЧЪ";
    if (ks >= 0x6c0 && ks <= 0x6df) return (uint32_t)lower[ks - 0x6c0];
    if (ks >= 0x6e0 && ks <= 0x6ff) return (uint32_t)upper[ks - 0x6e0];
    if (ks == 0x6a3) return 0x401;
    if (ks == 0x6b3) return 0x451;
    return 0;
}

uint32_t keysymToChar(uint32_t ks, int numlock) {
    if (ks >= 0x20 && ks <= 0x7e) return ks;
    if (ks >= 0xa0 && ks <= 0xff) return ks;
    if (ks >= 0x1000100 && ks <= 0x110ffff) return ks - 0x1000000;
    if (ks >= 0xffb0 && ks <= 0xffb9) return numlock ? '0' + (ks - 0xffb0) : 0;
    switch (ks) {
        case 0xffaa: return '*';
        case 0xffab: return '+';
        case 0xffad: return '-';
        case 0xffae: return numlock ? '.' : 0;
        case 0xffaf: return '/';
        case 0xff80: return ' ';
        case 0xffbd: return '=';
        default: break;
    }
    if (ks >= 0x6a0 && ks <= 0x6ff) return cyrillic(ks);
    return 0;
}

}  // namespace

// ============================================================== connection ==

Display::~Display() {
    if (fd_ >= 0) close(fd_);
}

static bool parseDisplay(const std::string &d, std::string &host, int &num) {
    size_t colon = d.rfind(':');
    if (colon == std::string::npos) return false;
    host = d.substr(0, colon);
    std::string rest = d.substr(colon + 1);
    size_t dot = rest.find('.');
    if (dot != std::string::npos) rest = rest.substr(0, dot);
    if (rest.empty()) return false;
    num = atoi(rest.c_str());
    return true;
}

bool Display::connectSocket(const std::string &disp, std::string &err) {
    std::string host;
    int num = 0;
    if (!parseDisplay(disp, host, num)) {
        err = "Cannot understand DISPLAY=\"" + disp + "\"";
        return false;
    }
    if (host.empty() || host == "unix") {
        struct sockaddr_un sa;
        std::memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        std::string path = "/tmp/.X11-unix/X" + std::to_string(num);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            err = "Cannot create a socket";
            return false;
        }
        std::snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path.c_str());
        if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) {
            fd_ = fd;
            return true;
        }
        close(fd);
        // Linux also offers the same socket in the abstract namespace
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        std::memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        std::memcpy(sa.sun_path + 1, path.c_str(), path.size());
        if (connect(fd, (struct sockaddr *)&sa, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + path.size())) == 0) {
            fd_ = fd;
            return true;
        }
        close(fd);
        err = "Cannot connect to the X server at " + path;
        return false;
    }
    // TCP (for example "localhost:10.0" from ssh -X); only numeric addresses and "localhost"
    struct sockaddr_in sin;
    std::memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)(6000 + num));
    std::string h = host == "localhost" ? "127.0.0.1" : host;
    if (inet_pton(AF_INET, h.c_str(), &sin.sin_addr) != 1) {
        err = "Cannot connect to X display \"" + disp + "\" (only local displays and numeric addresses are supported)";
        return false;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sin, sizeof sin) != 0) {
        if (fd >= 0) close(fd);
        err = "Cannot connect to the X server at " + disp;
        return false;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    fd_ = fd;
    return true;
}

// Looks for a MIT-MAGIC-COOKIE-1 for this display in ~/.Xauthority.
bool Display::authenticate(const std::string &disp, std::string &) {
    std::string host;
    int num = 0;
    parseDisplay(disp, host, num);
    const char *xa = getenv("XAUTHORITY");
    std::string path = xa && *xa ? xa : (getenv("HOME") ? std::string(getenv("HOME")) + "/.Xauthority" : "");
    FILE *f = path.empty() ? NULL : fopen(path.c_str(), "rb");
    if (!f) return true;  // no cookie file: the server may allow us anyway
    char myhost[256] = "";
    gethostname(myhost, sizeof myhost - 1);
    std::string numstr = std::to_string(num), best;
    int bestScore = -1;
    for (;;) {
        unsigned char h[2];
        if (fread(h, 1, 2, f) != 2) break;
        unsigned family = (h[0] << 8) | h[1];
        std::string parts[4];
        bool ok = true;
        for (int i = 0; i < 4 && ok; i++) {
            unsigned char l[2];
            if (fread(l, 1, 2, f) != 2) {
                ok = false;
                break;
            }
            size_t n = (l[0] << 8) | l[1];
            parts[i].resize(n);
            if (n && fread(&parts[i][0], 1, n, f) != n) ok = false;
        }
        if (!ok) break;
        // parts: address, display number, name, data
        if (parts[2] != "MIT-MAGIC-COOKIE-1") continue;
        if (!parts[1].empty() && parts[1] != numstr) continue;
        int score = 0;
        if (family == 256 && parts[0] == myhost) score = 3;
        else if (family == 65535) score = 2;
        else if (family == 256 || family == 0) score = 1;
        if (score > bestScore) {
            bestScore = score;
            best = parts[3];
        }
    }
    fclose(f);
    xauth_ = best;
    return true;
}

bool Display::open(std::string &err) {
    const char *dp = getenv("DISPLAY");
    if (!dp || !*dp) {
        err = "No X display found (the DISPLAY variable is not set).\nGhostReader needs a graphical desktop session (X11 or XWayland).";
        return false;
    }
    std::string disp = dp;
    if (!connectSocket(disp, err)) return false;
    authenticate(disp, err);
    fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
    fcntl(fd_, F_SETFD, FD_CLOEXEC);

    // connection setup
    static const char kName[] = "MIT-MAGIC-COOKIE-1";
    Out setup;
    setup.s.clear();
    setup.u8('l').u8(0).u16(11).u16(0);
    setup.u16(xauth_.empty() ? 0 : (unsigned)(sizeof kName - 1)).u16((unsigned)xauth_.size()).u16(0);
    if (!xauth_.empty()) {
        setup.bytes(kName, sizeof kName - 1).pad4();
        setup.bytes(xauth_.data(), xauth_.size()).pad4();
    }
    if (!writeAll(setup.s.data(), setup.s.size())) {
        err = "The X server closed the connection.";
        return false;
    }
    // reply: 8-byte header then additional data
    std::string head;
    while (rbuf_.size() < 8) {
        struct pollfd pf = {fd_, POLLIN, 0};
        if (poll(&pf, 1, 10000) <= 0) {
            err = "The X server did not answer.";
            return false;
        }
        char tmp[4096];
        ssize_t n = recv(fd_, tmp, sizeof tmp, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            err = "The X server closed the connection.";
            return false;
        }
        if (n > 0) rbuf_.append(tmp, (size_t)n);
    }
    size_t addl = (size_t)rd16(rbuf_, 6) * 4;
    while (rbuf_.size() < 8 + addl) {
        struct pollfd pf = {fd_, POLLIN, 0};
        if (poll(&pf, 1, 10000) <= 0) {
            err = "The X server did not answer.";
            return false;
        }
        char tmp[4096];
        ssize_t n = recv(fd_, tmp, sizeof tmp, 0);
        if (n > 0) rbuf_.append(tmp, (size_t)n);
        else if (n == 0) {
            err = "The X server closed the connection.";
            return false;
        }
    }
    std::string rep = rbuf_.substr(0, 8 + addl);
    rbuf_.erase(0, 8 + addl);
    if (rd8(rep, 0) != 1) {
        size_t rl = rd8(rep, 1);
        err = "The X server refused the connection: " + rep.substr(8, rl) +
              "\n(Check that you are allowed to use this display: DISPLAY / XAUTHORITY.)";
        return false;
    }
    const std::string b = rep.substr(8);
    idBase_ = rd32(b, 4);
    idMask_ = rd32(b, 8);
    size_t vendorLen = rd16(b, 16);
    maxReq_ = (size_t)rd16(b, 18) * 4;
    unsigned nroots = rd8(b, 20), nformats = rd8(b, 21);
    imageByteOrder_ = (int)rd8(b, 22);
    minKey_ = (int)rd8(b, 26);
    maxKey_ = (int)rd8(b, 27);
    size_t off = 32 + ((vendorLen + 3) & ~(size_t)3);
    struct Fmt {
        int depth, bpp, pad;
    };
    std::vector<Fmt> fmts;
    for (unsigned i = 0; i < nformats; i++, off += 8) fmts.push_back({(int)rd8(b, off), (int)rd8(b, off + 1), (int)rd8(b, off + 2)});
    if (nroots == 0) {
        err = "The X server reported no screens.";
        return false;
    }
    root_ = rd32(b, off);
    screenW_ = (int)rd16(b, off + 20);
    screenH_ = (int)rd16(b, off + 22);
    rootVisual_ = rd32(b, off + 32);
    rootDepth_ = (int)rd8(b, off + 38);
    unsigned ndepths = rd8(b, off + 39);
    size_t p = off + 40;
    redMask_ = 0xFF0000;
    greenMask_ = 0xFF00;
    blueMask_ = 0xFF;
    for (unsigned i = 0; i < ndepths; i++) {
        unsigned nvis = rd16(b, p + 2);
        p += 8;
        for (unsigned v = 0; v < nvis; v++, p += 24) {
            if (rd32(b, p) == rootVisual_) {
                redMask_ = rd32(b, p + 8);
                greenMask_ = rd32(b, p + 12);
                blueMask_ = rd32(b, p + 16);
            }
        }
    }
    bpp_ = 32;
    scanlinePad_ = 32;
    for (size_t i = 0; i < fmts.size(); i++)
        if (fmts[i].depth == rootDepth_) {
            bpp_ = fmts[i].bpp;
            scanlinePad_ = fmts[i].pad;
        }
    if (!(bpp_ == 32 || bpp_ == 16)) {
        err = "Unsupported screen format (" + std::to_string(rootDepth_) + "-bit color, " + std::to_string(bpp_) + " bits per pixel).";
        return false;
    }
    idShift_ = 0;
    while (idShift_ < 32 && !((idMask_ >> idShift_) & 1)) idShift_++;
    idNext_ = 1;
    loadDpi();
    loadKeymap();
    return true;
}

// ------------------------------------------------------------------ I/O -----
bool Display::writeAll(const void *buf, size_t n) {
    const char *p = (const char *)buf;
    while (n > 0) {
        ssize_t w = ::send(fd_, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pf = {fd_, POLLOUT | POLLIN, 0};
            poll(&pf, 1, 5000);
            if (pf.revents & POLLIN) {  // keep reading so the server can never block on us
                char tmp[8192];
                ssize_t r = recv(fd_, tmp, sizeof tmp, 0);
                if (r > 0) rbuf_.append(tmp, (size_t)r);
                else if (r == 0) {
                    dead_ = true;
                    return false;
                }
            }
            if (pf.revents & (POLLERR | POLLHUP)) {
                dead_ = true;
                return false;
            }
            continue;
        }
        dead_ = true;
        return false;
    }
    return true;
}

void Display::flush() {
    if (!wbuf_.empty() && !dead_) {
        std::string tmp;
        tmp.swap(wbuf_);
        writeAll(tmp.data(), tmp.size());
    }
}

void Display::send(const std::string &req) {
    wbuf_ += req;
    seq_ = (uint16_t)(seq_ + 1);
    if (wbuf_.size() > 200000) flush();
}

uint32_t Display::newId() { return idBase_ | ((idNext_++) << idShift_); }

// Reads from the socket into rbuf_.  Returns false when the connection is gone.
static bool fillBuf(int fd, std::string &rbuf, bool block, bool &dead) {
    if (block) {
        struct pollfd pf = {fd, POLLIN, 0};
        poll(&pf, 1, 10000);
    }
    for (;;) {
        char tmp[65536];
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n > 0) {
            rbuf.append(tmp, (size_t)n);
            if ((size_t)n < sizeof tmp) return true;
            continue;
        }
        if (n == 0) {
            dead = true;
            return false;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return true;
        dead = true;
        return false;
    }
}

bool Display::readPacket(std::string &pkt) {
    if (rbuf_.size() < 32) return false;
    size_t need = 32;
    if ((unsigned char)rbuf_[0] == 1) need += (size_t)rd32(rbuf_, 4) * 4;
    if (rbuf_.size() < need) return false;
    pkt = rbuf_.substr(0, need);
    rbuf_.erase(0, need);
    return true;
}

// Waits for the reply to request `seq`.  Anything else that arrives meanwhile is only QUEUED (never
// handled here), so handlers can safely ask the server questions without nesting waits.
bool Display::waitReply(uint16_t seq, std::string &reply) {
    flush();
    int idle = 0;
    for (int guard = 0; guard < 100000 && !dead_; guard++) {
        std::map<uint16_t, std::string>::iterator ri = replies_.find(seq);
        if (ri != replies_.end()) {
            reply = ri->second;
            replies_.erase(ri);
            return true;
        }
        std::string pkt;
        while (readPacket(pkt)) {
            unsigned t = rd8(pkt, 0);
            if (t == 1) {
                if ((uint16_t)rd16(pkt, 2) == seq) {
                    reply = pkt;
                    return true;
                }
                replies_[(uint16_t)rd16(pkt, 2)] = pkt;
            } else if (t == 0 && (uint16_t)rd16(pkt, 2) == seq) {  // the request failed
                if (debugOn()) std::fprintf(stderr, "X error %u for request %u\n", rd8(pkt, 1), (unsigned)seq);
                return false;
            } else {
                deferred_.push_back(pkt);
            }
        }
        struct pollfd pf = {fd_, POLLIN, 0};
        if (poll(&pf, 1, 4000) <= 0 && ++idle >= 3) return false;  // the server is not answering
        if (!fillBuf(fd_, rbuf_, false, dead_)) return false;
    }
    return false;
}

bool Display::pump() {
    flush();
    if (dead_) return false;
    fillBuf(fd_, rbuf_, false, dead_);
    for (;;) {
        if (!deferred_.empty()) {
            std::string pkt = deferred_.front();
            deferred_.pop_front();
            handlePacket(pkt);
            continue;
        }
        std::string pkt;
        if (!readPacket(pkt)) break;
        if (rd8(pkt, 0) == 1) {  // a stray reply: nobody is waiting for it any more
            continue;
        }
        handlePacket(pkt);
    }
    if (keymapDirty_) {
        keymapDirty_ = false;
        loadKeymap();
    }
    return !dead_;
}

bool Display::next(Event &ev) {
    if (events_.empty()) return false;
    ev = events_.front();
    events_.pop_front();
    return true;
}

// =============================================================== atoms, props
uint32_t Display::atom(const char *name, bool create) {
    std::map<std::string, uint32_t>::iterator it = atoms_.find(name);
    if (it != atoms_.end()) return it->second;
    Out r(16, create ? 0 : 1);
    r.u16((unsigned)std::strlen(name)).u16(0).bytes(name, std::strlen(name));
    send(r.done());
    std::string rep;
    uint32_t a = 0;
    if (waitReply(seq_, rep)) a = rd32(rep, 8);
    atoms_[name] = a;
    return a;
}

void Display::changeProperty(uint32_t win, uint32_t prop, uint32_t type, int format, const void *data, size_t units, int mode) {
    size_t unitBytes = (size_t)format / 8;
    size_t chunkUnits = std::max<size_t>(1, (std::min<size_t>(maxReq_, 65535u * 4) - 64) / unitBytes);
    const char *p = (const char *)data;
    bool first = true;
    do {
        size_t n = std::min(units, chunkUnits);
        Out r(18, first ? (unsigned)mode : 2);
        r.u32(win).u32(prop).u32(type).u8((unsigned)format).u8(0).u16(0).u32((uint32_t)n);
        if (n) r.bytes(p, n * unitBytes);
        send(r.done());
        p += n * unitBytes;
        units -= n;
        first = false;
    } while (units > 0);
}

bool Display::getProperty(uint32_t win, uint32_t prop, uint32_t type, bool del, std::string &value, uint32_t &gotType, int &format) {
    Out r(20, del ? 1 : 0);
    r.u32(win).u32(prop).u32(type).u32(0).u32(1000000);
    send(r.done());
    std::string rep;
    if (!waitReply(seq_, rep)) return false;
    format = (int)rd8(rep, 1);
    gotType = rd32(rep, 8);
    uint32_t len = rd32(rep, 16);
    size_t bytes = (size_t)len * (size_t)(format ? format / 8 : 0);
    value = rep.substr(32, std::min(bytes, rep.size() > 32 ? rep.size() - 32 : (size_t)0));
    return gotType != 0 || len == 0;
}

void Display::sendClientMessage(uint32_t dest, uint32_t mask, uint32_t type, uint32_t win, const uint32_t data[5]) {
    Out r(25, 0);
    r.u32(dest).u32(mask);
    r.u8(33).u8(32).u16(0).u32(win).u32(type);
    for (int i = 0; i < 5; i++) r.u32(data[i]);
    send(r.done());
}

// ================================================================= window ===
void Display::loadDpi() {
    dpi_ = 96;
    std::string v;
    uint32_t t;
    int f;
    if (getProperty(root_, 23 /*RESOURCE_MANAGER*/, 31 /*STRING*/, false, v, t, f)) {
        size_t p = v.find("Xft.dpi:");
        if (p != std::string::npos) {
            int d = atoi(v.c_str() + p + 8);
            if (d >= 72 && d <= 480) dpi_ = d;
        }
    }
}

bool Display::createWindow(const std::string &title, int w, int h, int minW, int minH, bool maximized) {
    // the atoms we need, requested together
    static const char *names[] = {"WM_PROTOCOLS", "WM_DELETE_WINDOW", "_NET_WM_NAME", "UTF8_STRING", "_NET_WM_ICON", "_NET_WM_STATE",
                                  "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_PID",
                                  "CLIPBOARD", "TARGETS", "TEXT", "text/plain;charset=utf-8", "text/plain", "text/uri-list", "_GR_SEL",
                                  "XdndAware", "XdndEnter", "XdndPosition", "XdndStatus", "XdndLeave", "XdndDrop", "XdndFinished",
                                  "XdndSelection", "XdndActionCopy", "XdndTypeList", "INCR", "_GR_DND", "WM_SIZE_HINTS", "ATOM",
                                  "CARDINAL", "WM_CLIENT_MACHINE", "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_NORMAL"};
    std::vector<uint16_t> seqs;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        Out r(16, 0);
        r.u16((unsigned)std::strlen(names[i])).u16(0).bytes(names[i], std::strlen(names[i]));
        send(r.done());
        seqs.push_back(seq_);
    }
    for (size_t i = 0; i < seqs.size(); i++) {
        std::string rep;
        atoms_[names[i]] = waitReply(seqs[i], rep) ? rd32(rep, 8) : 0;
    }
    atoms_["PRIMARY"] = 1;
    atoms_["STRING"] = 31;

    winW_ = w;
    winH_ = h;
    win_ = newId();
    {
        Out r(1, (unsigned)rootDepth_);
        r.u32(win_).u32(root_).u16(0).u16(0).u16((unsigned)w).u16((unsigned)h).u16(0).u16(1 /*InputOutput*/).u32(0 /*CopyFromParent*/);
        // CWBackPixmap (None) | CWEventMask
        r.u32(0x1 | 0x800).u32(0);
        uint32_t mask = 1 | 4 | 8 | 0x10 | 0x20 | 0x40 | 0x8000 | 0x20000 | 0x200000 | 0x400000;
        r.u32(mask);
        send(r.done());
    }
    gc_ = newId();
    {
        Out r(55, 0);
        r.u32(gc_).u32(win_).u32(0x10000 /*graphics-exposures*/).u32(0);
        send(r.done());
    }
    setTitle(title);
    {  // WM_CLASS: instance, class (the class matches StartupWMClass in the .desktop file)
        const char cls[] = "GhostReader\0GhostReader";
        changeProperty(win_, 67, 31, 8, cls, sizeof cls);
    }
    {
        uint32_t proto = atoms_["WM_DELETE_WINDOW"];
        changeProperty(win_, atoms_["WM_PROTOCOLS"], 4 /*ATOM*/, 32, &proto, 1);
        uint32_t pid = (uint32_t)getpid();
        changeProperty(win_, atoms_["_NET_WM_PID"], 6 /*CARDINAL*/, 32, &pid, 1);
        uint32_t ver = 5;
        changeProperty(win_, atoms_["XdndAware"], 4, 32, &ver, 1);
        uint32_t wt = atoms_["_NET_WM_WINDOW_TYPE_NORMAL"];
        changeProperty(win_, atoms_["_NET_WM_WINDOW_TYPE"], 4, 32, &wt, 1);
        char host[256] = "";
        gethostname(host, sizeof host - 1);
        changeProperty(win_, 36 /*WM_CLIENT_MACHINE*/, 31, 8, host, std::strlen(host));
        // WM_NORMAL_HINTS: PSize | PMinSize
        uint32_t nh[18];
        std::memset(nh, 0, sizeof nh);
        nh[0] = 8 | 16;
        nh[3] = (uint32_t)w;
        nh[4] = (uint32_t)h;
        nh[5] = (uint32_t)minW;
        nh[6] = (uint32_t)minH;
        changeProperty(win_, 40, atoms_["WM_SIZE_HINTS"], 32, nh, 18);
        // WM_HINTS: InputHint | StateHint (normal), input = true
        uint32_t hints[9] = {1 | 2, 1, 1, 0, 0, 0, 0, 0, 0};
        changeProperty(win_, 35, 35, 32, hints, 9);
        if (maximized) {
            uint32_t st[2] = {atoms_["_NET_WM_STATE_MAXIMIZED_VERT"], atoms_["_NET_WM_STATE_MAXIMIZED_HORZ"]};
            changeProperty(win_, atoms_["_NET_WM_STATE"], 4, 32, st, 2);
            maximized_ = true;
        }
    }
    // cursors from the standard "cursor" font
    {
        uint32_t font = newId();
        Out r(45, 0);
        static const char fn[] = "cursor";
        r.u32(font).u16(6).u16(0).bytes(fn, 6);
        send(r.done());
        static const int glyphs[3] = {68 /*left_ptr*/, 60 /*hand2*/, 152 /*xterm*/};
        for (int i = 0; i < 3; i++) {
            cursors_[i] = newId();
            Out c(94, 0);
            c.u32(cursors_[i]).u32(font).u32(font).u16((unsigned)glyphs[i]).u16((unsigned)glyphs[i] + 1);
            c.u16(0).u16(0).u16(0).u16(0xffff).u16(0xffff).u16(0xffff);
            send(c.done());
        }
        Out cl(46, 0);  // CloseFont (the cursors keep what they need)
        cl.u32(font);
        send(cl.done());
    }
    flush();
    return !dead_;
}

void Display::setTitle(const std::string &title) {
    if (!win_) return;
    changeProperty(win_, atoms_["_NET_WM_NAME"], atoms_["UTF8_STRING"], 8, title.data(), title.size());
    changeProperty(win_, 39 /*WM_NAME*/, atoms_["UTF8_STRING"], 8, title.data(), title.size());
    changeProperty(win_, 37 /*WM_ICON_NAME*/, atoms_["UTF8_STRING"], 8, title.data(), title.size());
}

void Display::setIcon(const std::vector<std::vector<uint32_t> > &images, const std::vector<std::pair<int, int> > &sizes) {
    std::vector<uint32_t> all;
    for (size_t i = 0; i < images.size(); i++) {
        all.push_back((uint32_t)sizes[i].first);
        all.push_back((uint32_t)sizes[i].second);
        all.insert(all.end(), images[i].begin(), images[i].end());
    }
    if (!all.empty()) changeProperty(win_, atoms_["_NET_WM_ICON"], 6, 32, all.data(), all.size());
}

void Display::mapWindow() {
    Out r(8, 0);
    r.u32(win_);
    send(r.done());
    flush();
}

void Display::setFullscreen(bool on) {
    uint32_t d[5] = {on ? 1u : 0u, atoms_["_NET_WM_STATE_FULLSCREEN"], 0, 1, 0};
    sendClientMessage(root_, 0x180000, atoms_["_NET_WM_STATE"], win_, d);
    flush();
}

void Display::updateWmState() {
    std::string v;
    uint32_t t;
    int f;
    bool fs = false, mv = false, mh = false;
    if (getProperty(win_, atoms_["_NET_WM_STATE"], 4, false, v, t, f) && f == 32) {
        for (size_t i = 0; i + 4 <= v.size(); i += 4) {
            uint32_t a = rd32(v, i);
            if (a == atoms_["_NET_WM_STATE_FULLSCREEN"]) fs = true;
            if (a == atoms_["_NET_WM_STATE_MAXIMIZED_VERT"]) mv = true;
            if (a == atoms_["_NET_WM_STATE_MAXIMIZED_HORZ"]) mh = true;
        }
    }
    bool mx = mv && mh;
    if (fs != fullscreen_ || mx != maximized_) {
        fullscreen_ = fs;
        maximized_ = mx;
        Event e;
        e.type = EV_WMSTATE;
        events_.push_back(e);
    }
}

void Display::setCursor(int kind) {
    if (kind == curCursor_ || kind < 0 || kind > 2 || !cursors_[kind]) return;
    curCursor_ = kind;
    Out r(2, 0);
    r.u32(win_).u32(0x4000).u32(cursors_[kind]);
    send(r.done());
}

// ================================================================ drawing ====
void Display::present(const uint32_t *px, int stride, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || !win_) return;
    const bool plain = bpp_ == 32 && redMask_ == 0xFF0000 && greenMask_ == 0xFF00 && blueMask_ == 0xFF && imageByteOrder_ == 0;
    const size_t bytesPerPx = (size_t)bpp_ / 8;
    size_t rowBytes = (((size_t)w * (size_t)bpp_ + (size_t)scanlinePad_ - 1) / (size_t)scanlinePad_) * ((size_t)scanlinePad_ / 8);
    size_t cap = std::min<size_t>(maxReq_, 65535u * 4);  // plain requests only (no BIG-REQUESTS)
    size_t maxData = cap > 64 ? cap - 64 : 1024;
    int rowsPer = (int)std::max<size_t>(1, maxData / rowBytes);
    std::string data;
    for (int y0 = 0; y0 < h; y0 += rowsPer) {
        int n = std::min(rowsPer, h - y0);
        data.assign(rowBytes * (size_t)n, 0);
        for (int r = 0; r < n; r++) {
            const uint32_t *src = px + (size_t)(y + y0 + r) * (size_t)stride + (size_t)x;
            char *dst = &data[(size_t)r * rowBytes];
            if (plain) {
                std::memcpy(dst, src, (size_t)w * 4);
            } else if (bpp_ == 32) {
                for (int i = 0; i < w; i++) {
                    uint32_t c = src[i], rr = (c >> 16) & 255, gg = (c >> 8) & 255, bb = c & 255;
                    auto place = [](uint32_t mask, uint32_t v) -> uint32_t {
                        int sh = 0;
                        while (mask && !((mask >> sh) & 1)) sh++;
                        return (v << sh) & mask;
                    };
                    uint32_t o = place(redMask_, rr) | place(greenMask_, gg) | place(blueMask_, bb);
                    if (imageByteOrder_ == 1) o = __builtin_bswap32(o);
                    std::memcpy(dst + (size_t)i * 4, &o, 4);
                }
            } else {  // 16 bits per pixel (5-6-5)
                for (int i = 0; i < w; i++) {
                    uint32_t c = src[i];
                    uint16_t o = (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F));
                    if (imageByteOrder_ == 1) o = (uint16_t)((o >> 8) | (o << 8));
                    std::memcpy(dst + (size_t)i * bytesPerPx, &o, 2);
                }
            }
        }
        Out r(72, 2 /*ZPixmap*/);
        r.u32(win_).u32(gc_).u16((unsigned)w).u16((unsigned)n).u16((unsigned)x).u16((unsigned)(y + y0)).u8(0).u8((unsigned)rootDepth_).u16(0);
        r.bytes(data.data(), data.size());
        send(r.done());
    }
    flush();
}

// ================================================================ keyboard ===
void Display::loadKeymap() {
    int count = maxKey_ - minKey_ + 1;
    Out r(101, 0);
    r.u8((unsigned)minKey_).u8((unsigned)count).u16(0);
    send(r.done());
    std::string rep;
    // Keep the old table usable while waiting: key events can be handled inside waitReply().
    if (!waitReply(seq_, rep)) return;
    int per = (int)rd8(rep, 1);
    size_t n = (size_t)rd32(rep, 4);
    std::vector<uint32_t> km;
    for (size_t i = 0; i < n; i++) km.push_back(rd32(rep, 32 + i * 4));
    keymap_.swap(km);
    perKey_ = per;
}

void Display::keyEvent(const std::string &pkt) {
    int code = (int)rd8(pkt, 1), state = (int)rd16(pkt, 28);
    Event e;
    e.type = EV_KEY;
    e.state = state;
    int idx = code - minKey_;
    uint32_t ks = 0;
    if (perKey_ > 0 && idx >= 0 && (size_t)(idx + 1) * (size_t)perKey_ <= keymap_.size()) {
        const uint32_t *k = &keymap_[(size_t)idx * (size_t)perKey_];
        bool shift = (state & MOD_SHIFT) != 0, lock = (state & MOD_LOCK) != 0;
        int group = (state >> 13) & 3;
        int col = 0;
        if ((state & MOD_ALTGR) && perKey_ >= 6) col = 4;
        else if (group && perKey_ >= 4) col = 2;
        uint32_t base = k[col];
        if (!base && col) base = k[0];
        // Caps Lock only affects letters
        bool letter = (base >= 'a' && base <= 'z') || (base >= 0xe0 && base <= 0xfe && base != 0xf7) || (base >= 0x6c0 && base <= 0x6df);
        bool useShift = shift != (lock && letter);
        if (useShift && col + 1 < perKey_ && k[col + 1]) ks = k[col + 1];
        else ks = base;
        if (!ks && perKey_ > 1) ks = k[1];
    }
    if (ks == KS_ISO_Left_Tab) ks = KS_Tab, e.state |= MOD_SHIFT;
    e.keysym = ks;
    e.ch = (state & (MOD_CTRL | MOD_ALT)) && !(state & MOD_ALTGR) ? 0 : keysymToChar(ks, (state & MOD_NUM) != 0);
    // Ctrl combinations still report the plain letter in `keysym` / `ch0`
    if ((state & MOD_CTRL) && !(state & MOD_ALT)) e.ch = 0;
    if (debugOn()) std::fprintf(stderr, "key code=%d state=%d keysym=0x%x ch=%u perKey=%d\n", code, state, ks, e.ch, perKey_);
    events_.push_back(e);
}

// ============================================================== clipboard ====
void Display::setClipboard(const std::string &utf8) {
    clipText_ = utf8;
    Out r(22, 0);
    r.u32(win_).u32(atoms_["CLIPBOARD"]).u32(0);
    send(r.done());
    flush();
}

void Display::setPrimary(const std::string &utf8) {
    primaryText_ = utf8;
    Out r(22, 0);
    r.u32(win_).u32(1).u32(0);
    send(r.done());
    flush();
}

void Display::requestPaste(bool primary) {
    pastePrimary_ = primary;
    pasteIncr_ = false;
    pasteTriedString_ = false;
    pasteBuf_.clear();
    Out r(24, 0);
    r.u32(win_).u32(primary ? 1u : atoms_["CLIPBOARD"]).u32(atoms_["UTF8_STRING"]).u32(atoms_["_GR_SEL"]).u32(0);
    send(r.done());
    flush();
}

static std::string toLatin1(const std::string &u) {
    std::string o;
    for (size_t i = 0; i < u.size();) {
        unsigned char c = (unsigned char)u[i];
        uint32_t cp;
        int n;
        if (c < 0x80) cp = c, n = 1;
        else if ((c >> 5) == 6) cp = c & 31, n = 2;
        else if ((c >> 4) == 14) cp = c & 15, n = 3;
        else cp = c & 7, n = 4;
        for (int k = 1; k < n && i + (size_t)k < u.size(); k++) cp = (cp << 6) | ((unsigned char)u[i + (size_t)k] & 63);
        i += (size_t)n;
        o.push_back(cp < 256 ? (char)cp : '?');
    }
    return o;
}

static std::string fromLatin1(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) o.push_back((char)c);
        else {
            o.push_back((char)(0xC0 | (c >> 6)));
            o.push_back((char)(0x80 | (c & 63)));
        }
    }
    return o;
}

void Display::handleSelectionRequest(const std::string &pkt) {
    uint32_t requestor = rd32(pkt, 12), selection = rd32(pkt, 16), target = rd32(pkt, 20), prop = rd32(pkt, 24), time = rd32(pkt, 4);
    if (!prop) prop = target;
    const std::string *text = selection == atoms_["CLIPBOARD"] ? &clipText_ : (selection == 1 ? &primaryText_ : NULL);
    uint32_t result = prop;
    if (!text) {
        result = 0;
    } else if (target == atoms_["TARGETS"]) {
        uint32_t t[] = {atoms_["TARGETS"], atoms_["UTF8_STRING"], 31, atoms_["TEXT"], atoms_["text/plain;charset=utf-8"], atoms_["text/plain"]};
        changeProperty(requestor, prop, 4, 32, t, 6);
    } else if (target == atoms_["UTF8_STRING"] || target == atoms_["text/plain;charset=utf-8"]) {
        changeProperty(requestor, prop, atoms_["UTF8_STRING"], 8, text->data(), text->size());
    } else if (target == 31 || target == atoms_["TEXT"] || target == atoms_["text/plain"]) {
        std::string l = toLatin1(*text);
        changeProperty(requestor, prop, 31, 8, l.data(), l.size());
    } else {
        result = 0;
    }
    Out r(25, 0);
    r.u32(requestor).u32(0);
    r.u8(31).u8(0).u16(0).u32(time).u32(requestor).u32(selection).u32(target).u32(result);
    for (int i = 0; i < 2; i++) r.u32(0);
    send(r.done());
    flush();
}

std::string Display::readTextProperty(uint32_t win, uint32_t prop) {
    std::string v;
    uint32_t t = 0;
    int f = 0;
    getProperty(win, prop, 0, true, v, t, f);
    if (t == atoms_["INCR"]) {
        pasteIncr_ = true;
        return "";
    }
    if (t == 31 /*STRING*/) return fromLatin1(v);
    return v;
}

void Display::handleSelectionNotify(const std::string &pkt) {
    uint32_t selection = rd32(pkt, 12), target = rd32(pkt, 16), prop = rd32(pkt, 20);
    if (selection == atoms_["XdndSelection"]) {
        std::string text;
        bool ok = prop != 0;
        if (ok) text = readTextProperty(win_, prop);
        Event e;
        e.type = EV_DROP;
        e.text = text;
        if (ok) events_.push_back(e);
        finishDrop(ok);
        return;
    }
    if (!prop) {
        if (!pasteTriedString_ && target == atoms_["UTF8_STRING"]) {  // try plain STRING
            pasteTriedString_ = true;
            Out r(24, 0);
            r.u32(win_).u32(pastePrimary_ ? 1u : atoms_["CLIPBOARD"]).u32(31).u32(atoms_["_GR_SEL"]).u32(0);
            send(r.done());
            flush();
            return;
        }
        Event e;
        e.type = EV_PASTE;  // empty = nothing to paste
        events_.push_back(e);
        return;
    }
    std::string text = readTextProperty(win_, prop);
    if (pasteIncr_) {
        pasteBuf_.clear();
        return;  // the pieces arrive as PropertyNotify events
    }
    if (target == 31 && false) text = fromLatin1(text);
    Event e;
    e.type = EV_PASTE;
    e.text = text;
    events_.push_back(e);
}

void Display::handleProperty(const std::string &pkt) {
    uint32_t window = rd32(pkt, 4), a = rd32(pkt, 8), state = rd8(pkt, 16);
    if (window != win_) return;
    if (a == atoms_["_NET_WM_STATE"]) {
        updateWmState();
        return;
    }
    if (pasteIncr_ && a == atoms_["_GR_SEL"] && state == 0) {
        std::string v;
        uint32_t t;
        int f;
        getProperty(win_, a, 0, true, v, t, f);
        if (v.empty()) {
            pasteIncr_ = false;
            Event e;
            e.type = EV_PASTE;
            e.text = pasteBuf_;
            events_.push_back(e);
            pasteBuf_.clear();
        } else {
            pasteBuf_ += v;
            if (pasteBuf_.size() > 64u * 1024 * 1024) pasteIncr_ = false;
        }
    }
}

// ==================================================================== XDND ===
void Display::finishDrop(bool ok) {
    if (!dndSource_) return;
    uint32_t d[5] = {win_, ok ? 1u : 0u, ok ? atoms_["XdndActionCopy"] : 0u, 0, 0};
    sendClientMessage(dndSource_, 0, atoms_["XdndFinished"], dndSource_, d);
    flush();
    dndSource_ = 0;
}

void Display::handleClient(const std::string &pkt) {
    uint32_t type = rd32(pkt, 8);
    uint32_t d[5];
    for (int i = 0; i < 5; i++) d[i] = rd32(pkt, 12 + (size_t)i * 4);
    if (type == atoms_["WM_PROTOCOLS"]) {
        if (d[0] == atoms_["WM_DELETE_WINDOW"]) {
            Event e;
            e.type = EV_CLOSE;
            events_.push_back(e);
        }
        return;
    }
    if (type == atoms_["XdndEnter"]) {
        dndSource_ = d[0];
        dndVersion_ = (int)(d[1] >> 24);
        dndTypes_.clear();
        if (d[1] & 1) {
            std::string v;
            uint32_t t;
            int f;
            if (getProperty(dndSource_, atoms_["XdndTypeList"], 4, false, v, t, f) && f == 32)
                for (size_t i = 0; i + 4 <= v.size(); i += 4) dndTypes_.push_back(rd32(v, i));
        } else {
            for (int i = 2; i < 5; i++)
                if (d[i]) dndTypes_.push_back(d[i]);
        }
        dndTarget_ = 0;
        const char *prefer[] = {"text/uri-list", "text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
        for (int k = 0; k < 4 && !dndTarget_; k++)
            for (size_t i = 0; i < dndTypes_.size(); i++)
                if (dndTypes_[i] == atoms_[prefer[k]]) {
                    dndTarget_ = dndTypes_[i];
                    break;
                }
        if (!dndTarget_)
            for (size_t i = 0; i < dndTypes_.size(); i++)
                if (dndTypes_[i] == 31) dndTarget_ = 31;
        return;
    }
    if (type == atoms_["XdndPosition"]) {
        uint32_t reply[5] = {win_, dndTarget_ ? 1u : 0u, 0, 0, dndTarget_ ? atoms_["XdndActionCopy"] : 0u};
        sendClientMessage(d[0], 0, atoms_["XdndStatus"], d[0], reply);
        flush();
        return;
    }
    if (type == atoms_["XdndLeave"]) {
        dndSource_ = 0;
        return;
    }
    if (type == atoms_["XdndDrop"]) {
        if (!dndTarget_) {
            finishDrop(false);
            return;
        }
        Out r(24, 0);
        r.u32(win_).u32(atoms_["XdndSelection"]).u32(dndTarget_).u32(atoms_["_GR_DND"]).u32(d[2]);
        send(r.done());
        flush();
        return;
    }
}

// ============================================================ event routing ==
void Display::handlePacket(const std::string &pkt) {
    unsigned type = rd8(pkt, 0) & 0x7f;
    switch (type) {
        case 0:
            if (debugOn()) std::fprintf(stderr, "X error: code %u, request opcode %u\n", rd8(pkt, 1), rd8(pkt, 10));
            break;
        case 2:
            keyEvent(pkt);
            break;
        case 4:
        case 5: {
            int b = (int)rd8(pkt, 1), state = (int)rd16(pkt, 28);
            Event e;
            e.x = rds16(pkt, 24);
            e.y = rds16(pkt, 26);
            e.state = state;
            e.button = b;
            if (b >= 1 && b <= 3) {
                e.type = type == 4 ? EV_BUTTON_DOWN : EV_BUTTON_UP;
                events_.push_back(e);
            } else if (type == 4 && b >= 4 && b <= 7) {
                e.type = EV_WHEEL;
                if (b == 4) e.dy = -1;
                else if (b == 5) e.dy = 1;
                else if (b == 6) e.dx = -1;
                else e.dx = 1;
                events_.push_back(e);
            } else if (type == 4 && b == 8) {
                e.type = EV_BACK;
                events_.push_back(e);
            } else if (type == 4 && b == 9) {
                e.type = EV_FORWARD;
                events_.push_back(e);
            }
            break;
        }
        case 6: {
            Event e;
            e.type = EV_MOTION;
            e.x = rds16(pkt, 24);
            e.y = rds16(pkt, 26);
            e.state = (int)rd16(pkt, 28);
            events_.push_back(e);
            break;
        }
        case 8: {
            Event e;
            e.type = EV_LEAVE;
            events_.push_back(e);
            break;
        }
        case 9:
        case 10: {
            Event e;
            e.type = type == 9 ? EV_FOCUS_IN : EV_FOCUS_OUT;
            events_.push_back(e);
            break;
        }
        case 12: {
            if (rd16(pkt, 16) == 0) {  // last of a series of expose events
                Event e;
                e.type = EV_EXPOSE;
                events_.push_back(e);
            }
            break;
        }
        case 22: {  // ConfigureNotify
            int w = (int)rd16(pkt, 20), h = (int)rd16(pkt, 22);
            if (w > 0 && h > 0 && (w != winW_ || h != winH_)) {
                winW_ = w;
                winH_ = h;
                Event e;
                e.type = EV_RESIZE;
                e.w = w;
                e.h = h;
                events_.push_back(e);
            }
            break;
        }
        case 28:
            handleProperty(pkt);
            break;
        case 29:  // SelectionClear
            break;
        case 30:
            handleSelectionRequest(pkt);
            break;
        case 31:
            handleSelectionNotify(pkt);
            break;
        case 33:
            handleClient(pkt);
            break;
        case 34:  // MappingNotify: keyboard layout changed
            if (rd8(pkt, 4) == 1 || rd8(pkt, 4) == 0) keymapDirty_ = true;  // reloaded later, never nested
            break;
        default:
            break;
    }
}

}  // namespace xw
