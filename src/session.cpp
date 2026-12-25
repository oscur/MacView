#include "session.h"
#include "bonjour.h"
#include "aac_eld.h"
#include "zlib_lite.h"
#include <mstcpip.h>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kZrle = 16, kZlib = 6, kMedia = 1010;
constexpr double kMmPerPixel = 25.4 / 264;

void putF64(Bytes& b, double v) { uint64_t u; memcpy(&u, &v, 8); put64(b, u); }
void putF32(Bytes& b, float v) { uint32_t u; memcpy(&u, &v, 4); put32(b, u); }
Bytes setEncodings() {
    static const int list[] = {kMedia, 0, 0x44c, 0x44d, 0x44f, 0x450, 0x451, 0x453, 0x455, -223, -224, kZrle};
    Bytes b = {2, 0}; put16(b, uint32_t(std::size(list)));
    for (int e : list) put32(b, uint32_t(e));
    return b;
}
Bytes displayConfiguration(int pw, int ph, int sw, int sh, bool dynamic) {
    const uint32_t modes[5][4] = {{uint32_t(pw), uint32_t(ph), uint32_t(sw), uint32_t(sh)},
        {2880, 1800, 1440, 900}, {3840, 2160, 1920, 1080}, {2880, 1620, 1440, 810}, {2624, 1696, 1312, 848}};
    Bytes b = {0x1d, 0, 0, 0}; put16(b, 1); put16(b, 1); put32(b, 0);
    size_t d = b.size();
    put16(b, 0x9c + 5 * 0x1c);
    static const char name[] = "Screen Sharing Virtual Display";
    put(b, name, sizeof name - 1); b.resize(d + 0x7a);
    put32(b, dynamic); put32(b, 0);
    uint32_t mw = std::max<uint32_t>(pw, 3840), mh = std::max<uint32_t>(ph, 2160);
    putF32(b, float(mw * kMmPerPixel)); putF32(b, float(mh * kMmPerPixel)); put32(b, mw); put32(b, mh);
    put16(b, 0); put16(b, 0); put32(b, 7); put16(b, 5);
    for (auto& m : modes) { for (uint32_t v : m) put32(b, v); putF64(b, 60.0); put32(b, 0); }
    wr16(&b[2], uint32_t(b.size() - 4));
    return b;
}
Bytes viewerInfo() {
    Bytes b(66); b[0] = 0x21; wr16(&b[2], 62); wr16(&b[4], 1);
    wr32(&b[6], 2); wr32(&b[10], 6); wr32(&b[14], 1); wr32(&b[18], 0);
    wr32(&b[22], 26); wr32(&b[26], 6); wr32(&b[30], 2);
    b[34] = 0xb0; b[36] = 0x0c; b[37] = 3; b[38] = 0xb0; b[44] = 0x40; // the server messages we can read
    return b;
}
const Bytes kAutoPasteboard = {0x15, 0, 0, 1, 0, 0, 0, 0};
}

Session::Session(SessionConfig c, SessionEvents e, Renderer& r, AudioOut& a) : cfg_(std::move(c)), ev_(std::move(e)), ren_(r), audio_(a) {
    statsAt_ = now();
    files_ = std::make_unique<FileTransfers>([this](Bytes b) { return postBulk(std::move(b)); }, [this](const TransferStatus& t) { if (!quit_ && ev_.transfer) ev_.transfer(t); });
    threads_.reserve(8);
    threads_.emplace_back([this] { run(); });
}
Session::~Session() {
    quit_ = true;
    SOCKET s = tcp_.exchange(INVALID_SOCKET);
    if (s != INVALID_SOCKET) { shutdown(s, SD_BOTH); closesocket(s); }
    { std::lock_guard<std::mutex> l(om_); }
    ocv_.notify_all(); bcv_.notify_all(); dcv_.notify_all(); files_->stop();
    threads_[0].join(); // it is the only thread that starts others
    for (size_t i = 1; i < threads_.size(); i++) threads_[i].join();
    files_.reset();
    SecureZeroMemory(cfg_.password.data(), cfg_.password.size());
}
void Session::status(const char* s) { logf("session: %s", s); if (!quit_) ev_.status(s); }
void Session::die(const std::string& why) {
    if (quit_ || dead_.exchange(true)) return;
    logf("session ended: %s", why.c_str());
    SOCKET s = tcp_; if (s != INVALID_SOCKET) shutdown(s, SD_BOTH);
    { std::lock_guard<std::mutex> l(om_); } ocv_.notify_all(); bcv_.notify_all(); dcv_.notify_all();
    ev_.failed(why);
}

void Session::run() {
    try { connectTcp(); login(); serve(); }
    catch (std::exception& e) { die(e.what()); }
}

SOCKET Session::dial(const std::string& host, int& err) {
    addrinfoW hints{}, *res = nullptr; hints.ai_socktype = SOCK_STREAM; hints.ai_family = AF_UNSPEC;
    if (GetAddrInfoW(widen(host).c_str(), std::to_wstring(cfg_.port).c_str(), &hints, &res) || !res)
        throw Error("Could not find \"" + host + "\". Check the address.");
    SOCKET s = INVALID_SOCKET;
    for (auto* a = res; a && !quit_; a = a->ai_next) {
        s = socket(a->ai_family, SOCK_STREAM, IPPROTO_TCP);
        u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
        connect(s, a->ai_addr, int(a->ai_addrlen));
        fd_set w, x; bool done = false; err = WSAETIMEDOUT;
        for (int i = 0; i < 60 && !quit_ && !done; i++) {
            FD_ZERO(&w); FD_ZERO(&x); FD_SET(s, &w); FD_SET(s, &x); timeval tv{0, 100000};
            if (select(0, nullptr, &w, &x, &tv) > 0) { int l = sizeof err; getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &l); done = true; }
        }
        if (done && !err) { nb = 0; ioctlsocket(s, FIONBIO, &nb); addrLen_ = int(a->ai_addrlen); memcpy(&peer_, a->ai_addr, a->ai_addrlen); break; }
        closesocket(s); s = INVALID_SOCKET;
    }
    FreeAddrInfoW(res);
    return s;
}
void Session::connectTcp() {
    status("Connecting...");
    int err = 0; SOCKET s = dial(cfg_.host, err);
    if (s == INVALID_SOCKET && err != WSAECONNREFUSED && !quit_) { // perhaps it moved to another network
        in_addr v4;
        if (inet_pton(AF_INET, cfg_.host.c_str(), &v4) == 1) {
            status("Looking for the Mac...");
            if (std::string name = findMacByAddress(cfg_.host, quit_, 5); !name.empty()) { s = dial(name, err); if (s != INVALID_SOCKET && ev_.moved) ev_.moved(name); }
        }
    }
    if (s == INVALID_SOCKET) throw Error(err == WSAECONNREFUSED
        ? "The Mac refused the connection. Turn on Screen Sharing in System Settings > General > Sharing."
        : "The Mac did not answer. Check that it is awake, on this network, and that Screen Sharing is on.");
    BOOL on = TRUE; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&on), sizeof on);
    tcp_keepalive ka{1, 10000, 2000}; DWORD got; WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof ka, nullptr, 0, &got, nullptr, nullptr);
    int l = sizeof local_; getsockname(s, reinterpret_cast<sockaddr*>(&local_), &l);
    tcp_ = s;
}

// ---------------------------------------------------------------- bytes in and out
void Session::recvAll(uint8_t* p, size_t n) {
    while (n) {
        int r = recv(tcp_, reinterpret_cast<char*>(p), int(std::min<size_t>(n, 1 << 20)), 0);
        if (r <= 0) throw Error("The Mac closed the connection.");
        p += r; n -= r;
    }
}
void Session::fill(size_t n) {
    if (inAt_ && inAt_ == in_.size()) { in_.clear(); inAt_ = 0; }
    while (in_.size() - inAt_ < n) {
        if (!rx_) { size_t want = n - (in_.size() - inAt_), at = in_.size(); in_.resize(at + want); recvAll(&in_[at], want); continue; }
        uint8_t h[2]; recvAll(h, 2);
        size_t len = rd16(h);
        if (len < 32 || len % 16) throw Error("The encrypted connection to the Mac fell out of step.");
        Bytes c(len); recvAll(c.data(), len); rx_->decrypt(c.data(), len);
        uint8_t seq[4]; wr32(seq, rxSeq_++);
        auto t = sha1(seq, 4, c.data(), len - 20);
        size_t body = rd16(c.data());
        if (memcmp(t.data(), &c[len - 20], 20) || body + 22 > len) throw Error("The encrypted connection to the Mac failed its integrity check.");
        if (inAt_ > 1 << 20) { in_.erase(in_.begin(), in_.begin() + inAt_); inAt_ = 0; }
        in_.insert(in_.end(), c.begin() + 2, c.begin() + 2 + body);
    }
}
Bytes Session::need(size_t n) { fill(n); Bytes b(in_.begin() + inAt_, in_.begin() + inAt_ + n); inAt_ += n; return b; }
void Session::skip(size_t n) { while (n) { size_t k = std::min<size_t>(n, 65536); fill(k); inAt_ += k; n -= k; } }

void Session::rawSend(const Bytes& b) {
    for (size_t at = 0; at < b.size();) {
        int r = send(tcp_, reinterpret_cast<const char*>(&b[at]), int(b.size() - at), 0);
        if (r <= 0) throw Error("The connection to the Mac was lost.");
        at += r;
    }
}
void Session::post(Bytes b, int kind) {
    std::lock_guard<std::mutex> l(om_);
    if ((kind & 1) && !outq_.empty() && outq_.back().kind == kind) outq_.back().data = std::move(b); // only the latest position matters
    else if (outq_.size() < 5000) outq_.push_back({std::move(b), kind});
    ocv_.notify_one();
}
bool Session::postBulk(Bytes b) {
    std::unique_lock<std::mutex> l(om_);
    bcv_.wait(l, [&] { return quit_ || dead_ || bulk_.size() < 4; });
    if (quit_ || dead_) return false;
    bulk_.push_back(std::move(b)); ocv_.notify_one(); return true;
}
void Session::writer() {
    try {
        while (!quit_ && !dead_) {
            Out o;
            {
                std::unique_lock<std::mutex> l(om_);
                ocv_.wait(l, [&] { return quit_ || dead_ || !outq_.empty() || !bulk_.empty(); });
                if (quit_ || dead_) return;
                if (!outq_.empty()) { o = std::move(outq_.front()); outq_.pop_front(); }
                else { o = {std::move(bulk_.front()), 0}; bulk_.pop_front(); bcv_.notify_one(); }
            }
            if (o.kind >= 2) click_->encrypt(&o.data[2], 16);
            Bytes wire;
            for (size_t at = 0; at < o.data.size();) {
                size_t n = std::min<size_t>(o.data.size() - at, 65498);
                Bytes p; put16(p, uint32_t(n)); put(p, &o.data[at], n);
                p.resize((p.size() + 20 + 15) / 16 * 16 - 20);
                uint8_t seq[4]; wr32(seq, txSeq_++);
                auto t = sha1(seq, 4, p.data(), p.size()); put(p, t.data(), 20);
                tx_->encrypt(p.data(), p.size());
                put16(wire, uint32_t(p.size())); put(wire, p.data(), p.size());
                at += n;
            }
            rawSend(wire);
            if (o.kind & 1) Sleep(2); // lets moves pile into one instead of 1000 packets a second
        }
    } catch (std::exception& e) { die(e.what()); }
}

// ---------------------------------------------------------------- login
void Session::login() {
    status("Signing in...");
    DWORD ms = 15000; setsockopt(tcp_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof ms);
    Bytes v = need(12);
    std::string ver(v.begin(), v.end());
    logf("server version %s", ver.substr(0, 11).c_str());
    if (ver.compare(0, 11, "RFB 003.889")) throw Error("That computer answered, but it is not running macOS Screen Sharing.");
    rawSend(v);
    int n = need(1)[0];
    if (!n) { Bytes r = need(rd32(need(4).data()) & 0xffff); throw Error("The Mac refused: " + std::string(r.begin(), r.end())); }
    Bytes types = need(n);
    std::string list; for (int t : types) list += " " + std::to_string(t);
    logf("security types:%s", list.c_str());
    if (std::find(types.begin(), types.end(), 30) == types.end()) throw Error("The Mac does not offer sign-in with a macOS user name and password.");
    if (cfg_.user.size() > 63 || cfg_.password.size() > 63) throw Error("The user name or password is longer than the 63 bytes this sign-in method allows.");
    rawSend({30});
    Bytes h = need(4); Bytes g = {h[0], h[1]}; size_t len = rd16(&h[2]);
    if (len < 64 || len > 1024) throw Error("The Mac sent an unexpected key-exchange size.");
    Bytes p = need(len), theirs = need(len), mine(len);
    // An out-of-range public value would make the shared secret predictable.
    bool trivial = std::all_of(theirs.begin(), theirs.end() - 1, [](uint8_t c) { return !c; }) || !(theirs < p);
    if (trivial) throw Error("The Mac sent an invalid key.");
    randomBytes(mine.data(), len);
    Bytes pub = modExp(g, mine, p), secret = modExp(theirs, mine, p);
    wrap_ = md5(secret);
    Bytes cred(128); randomBytes(cred.data(), 128);
    memcpy(&cred[0], cfg_.user.c_str(), cfg_.user.size() + 1); memcpy(&cred[64], cfg_.password.c_str(), cfg_.password.size() + 1);
    Aes(wrap_.data(), 16).encrypt(cred.data(), 128);
    put(cred, pub.data(), len);
    rawSend(cred);
    SecureZeroMemory(secret.data(), len); SecureZeroMemory(mine.data(), len);
    if (rd32(need(4).data()))
        throw Error("The Mac did not accept that user name and password. If they are right, check that this user is allowed under System Settings > General > Sharing > Screen Sharing.");
    SecureZeroMemory(cfg_.password.data(), cfg_.password.size());
    rawSend({0x81});
    Bytes si = need(24); Bytes nm = need(std::min<uint32_t>(rd32(&si[20]), 65536));
    if (nm.size() < 22) throw Error("This Mac's Screen Sharing is too old for High Performance mode (macOS 14 or later is needed).");
    uint32_t flags = rd32(&nm[2]); const uint8_t* cap = &nm[6];
    auto takes = [&](int t) { return cap[t / 8] >> (7 - t % 8) & 1; };
    logf("server flags 0x%x, display configuration %d, media %d", flags, takes(0x1d), takes(0x1c));
    if (flags & 1 || !(flags & 2)) logf("warning: the Mac may allow this user to observe only");
    if (!takes(0x1d) || !takes(0x1c) || !takes(0x17) || !takes(0x10))
        throw Error("This Mac does not offer High Performance screen sharing. It needs Apple silicon and macOS 14 or later.");
    takesFiles_ = takes(0x20) && takes(0x22); logf("file transfer %d", int(takesFiles_));
    if (ev_.macName) ev_.macName(std::string(nm.begin() + 22, std::find(nm.begin() + 22, nm.end(), 0)));
    // The prelude goes in the clear and ends by asking for encryption.
    rawSend(viewerInfo()); rawSend({0x0a, 0, 0, 1}); rawSend(kAutoPasteboard);
    rawSend({0x12, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1}); rawSend({0x12, 0, 0, 2, 0, 1, 0, 0});
}

// ---------------------------------------------------------------- the control connection
void Session::serve() {
    deadline_ = now() + 15;
    for (;;) {
        uint8_t type = need(1)[0];
        if (double dl = deadline_; dl && now() > dl) throw Error("The Mac did not start its video stream in time."); // it speaks at least every 2 s
        if (sized_ && finalOffer_ && !offerOut_ && !videoCame_ && !pictured_ && soundHeard_ && layoutOk_ && now() - offeredAt_ > 3) fallBack();
        switch (type) {
        case 0: {
            Bytes h = need(3); int n = rd16(&h[1]);
            for (int i = 0; i < n; i++) {
                Bytes r = need(12); uint32_t enc = rd32(&r[8]);
                if (enc == uint32_t(-224)) break;
                rect(enc, rd16(&r[0]), rd16(&r[2]), rd16(&r[4]), rd16(&r[6]));
            }
            // Keep one one-pixel request outstanding: the picture itself comes over UDP.
            if (tx_ && layoutOk_ && now() - lastPoll_ > 0.05) { lastPoll_ = now(); post({3, 1, 0, 0, 0, 0, 0, 1, 0, 1}); }
            break;
        }
        case 1: { Bytes h = need(5); skip(6 * size_t(rd16(&h[3]))); break; }
        case 2: break;
        case 3: { Bytes h = need(7); skip(rd32(&h[3])); break; }
        case 0x14: {
            Bytes h = need(3); Bytes b = need(rd16(&h[1]));
            int cmd = b.size() >= 4 ? rd16(&b[2]) : 0;
            if (cmd != 4 && cmd != 11 && cmd != 12) logf("status %d", cmd);
            if (cmd == 1) throw Error("The person at the Mac ended the session.");
            if (cmd == 2 && tx_) post({0x0b, 0, 0, 0, 0, 0, 0, 0});
            if (cmd == 17 && tx_ && sized_) { // a login moved us to another user session: ask for our display again
                loginSwitch_ = true; loginUntil_ = now() + 45; layoutOk_ = portsOk_ = offerOut_ = false; deadline_ = now() + 45;
                sendDisplay(false);
            }
            break;
        }
        case 0x1f: {
            Bytes h = need(15); uint32_t raw = rd32(&h[7]), z = rd32(&h[11]);
            if (z > 100u << 20) throw Error("The Mac sent an oversized clipboard.");
            if (raw > 32u << 20) { skip(z); break; } // large pictures and files: not text
            Bytes a = need(z);
            try {
                Bytes b = z ? zlibInflate(a.data(), a.size(), raw + 64) : Bytes();
                size_t at = 0;
                auto u32 = [&] { if (at + 4 > b.size()) throw Error("short clipboard"); uint32_t v = rd32(&b[at]); at += 4; return v; };
                auto blob = [&] { uint32_t n = u32(); if (n > b.size() - at) throw Error("short clipboard"); std::string s(b.begin() + at, b.begin() + at + n); at += n; return s; };
                std::string text;
                while (at < b.size() && text.empty())
                    for (uint32_t f = u32(); f--;) {
                        std::string name = blob(); u32();
                        for (uint32_t t = u32(); t--;) { blob(); blob(); }
                        std::string data = blob();
                        if (name == "public.utf8-plain-text" && text.empty()) text = data;
                    }
                bool ours; { std::lock_guard<std::mutex> l(om_); ours = !text.empty() && text == lastSent_; lastSent_.clear(); }
                if (ours) logf("clipboard: the Mac has our text"); // not copied back: that would strip formatting from the PC's copy
                else if (!text.empty()) ev_.clipboard(text);
            } catch (std::exception& e) { logf("clipboard ignored: %s", e.what()); }
            break;
        }
        case 0x1e: { // where our drag was dropped
            Bytes h = need(11); uint32_t n = rd32(&h[7]); if (n > 4096) throw Error("The Mac sent an oversized folder name.");
            Bytes p = need(n); logf("files: the Mac named a folder for our drop");
            if (n && p[0] == '/' && ev_.dropFolder) ev_.dropFolder(rd32(&h[3]), std::string(p.begin(), p.end()));
            break;
        }
        case 0x20: { // a drag of the Mac's own files, or its end
            Bytes h = need(15); uint32_t raw = rd32(&h[7]), n = rd32(&h[11]); if (n >= 100u << 20) throw Error("The Mac sent an oversized drag.");
            Bytes z = need(n); std::vector<std::string> paths;
            try { if (n && raw <= 32u << 20) paths = dragPaths(zlibInflate(z.data(), n, raw + 64)); } catch (std::exception& e) { logf("drag ignored: %s", e.what()); }
            logf("files: the Mac's drag has %zu file(s)", paths.size()); if (ev_.macDrag) ev_.macDrag(paths);
            break;
        }
        case 0x22: { Bytes h = need(5); uint32_t n = rd32(&h[1]); if (n > 8u << 20) throw Error("The Mac sent an oversized piece of a file."); files_->receive(need(n)); break; }
        case 0x23: { Bytes h = need(17); int n = rd16(&h[1]); if (n > 14) skip(n - 14); break; }
        default: throw Error("The Mac sent a message this app does not know (" + std::to_string(type) + ").");
        }
    }
}

void Session::rect(uint32_t enc, int x, int y, int w, int h) {
    switch (enc) {
    case kMedia: mediaReply(need(rd16(need(2).data()))); break;
    case 0x44f: {
        Bytes b = need(36);
        if (rx_) throw Error("The Mac changed its encryption keys unexpectedly.");
        Aes(wrap_.data(), 16).decrypt(&b[4], 32);
        rx_ = std::make_unique<Aes>(&b[4], 16, &b[20]); tx_ = std::make_unique<Aes>(&b[4], 16, &b[20]);
        click_ = std::make_unique<Aes>(&b[4], 16);
        DWORD ms = 0; setsockopt(tcp_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&ms), sizeof ms);
        threads_.emplace_back([this] { writer(); });
        status("Preparing the Mac's display...");
        sendDisplay(true);
        post(setEncodings());
        Bytes a = {9, 0, 0, 1}; put32(a, 1000000); put32(a, 0); put32(a, 0x00010001); post(a);
        break;
    }
    case 0x450: {
        Bytes b = need(8); uint32_t id = rd32(&b[0]), n = rd32(&b[4]);
        if (n > 8u << 20) throw Error("The Mac sent an oversized pointer image.");
        Bytes z = need(n);
        if (n && w > 0 && h > 0 && w <= 512 && h <= 512) {
            try {
                size_t px = size_t(w) * h; Bytes raw = zlibInflate(z.data(), n, px * 5);
                if (raw.size() < px * 5) break;
                CursorShape s{w, h, x, y, Bytes(raw.begin(), raw.begin() + px * 4)};
                for (size_t i = 0; i < px; i++) s.bgra[i * 4 + 3] = raw[px * 4 + i];
                if (cursors_.size() > 500) cursors_.clear();
                cursors_[id] = s; ev_.cursor(s);
            } catch (std::exception& e) { logf("cursor ignored: %s", e.what()); }
        } else if (auto it = cursors_.find(id); !n && it != cursors_.end()) ev_.cursor(it->second);
        break;
    }
    case 0x451: layout(need(rd16(need(2).data()))); break;
    case 0x453: case 0x455: case 0x456: skip(rd16(need(2).data())); break;
    case 0x44c: case uint32_t(-223): break;
    case 0x44d: { Bytes b = need(10); skip(0x1c * size_t(rd16(&b[8]))); break; }
    case kZrle: case kZlib: skip(rd32(need(4).data())); break;
    case 0: skip(size_t(w) * h * 4); break;
    default: throw Error("The Mac sent a picture format this app does not know (" + std::to_string(int(enc)) + ").");
    }
}

void Session::sendDisplay(bool opening) {
    // The first display is always Apple's standard one, so macOS restores its saved window
    // arrangement; the size actually wanted follows once the stream has been negotiated.
    if (opening) post(displayConfiguration(3840, 2160, 1920, 1080, false));
    else post(displayConfiguration(cfg_.pixelW, cfg_.pixelH, cfg_.pointW, cfg_.pointH, true));
}
void Session::sendPixelSetup() {
    post({0, 0, 0, 0, 32, 32, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0});
    Bytes a = {9, 0, 0, 1}; put32(a, 1000000); put32(a, 0); put32(a, 0x00010001); post(a);
    post(kAutoPasteboard);
    lastPoll_ = now(); post({3, 1, 0, 0, 0, 0, 0, 1, 0, 1});
}
// A Mac can get into a state where it takes the display size asked for and sends sound, but never a picture (seen after
// its display settings were changed during a session). It then does send one at a size of its own choosing, which it
// remembers and prefers over some requests. So ask for other sizes in turn.
void Session::fallBack() {
    static const int sizes[][4] = {{2560, 1440, 2560, 1440}, {3840, 2160, 1920, 1080}, {1920, 1080, 1920, 1080}};
    while (triedSizes_ < int(std::size(sizes))) {
        auto& z = sizes[triedSizes_++]; if (z[0] == cfg_.pixelW && z[2] == cfg_.pointW) continue;
        logf("sound but no picture at %dx%d; asking for %dx%d", streamW_.load(), streamH_.load(), z[0], z[1]); status("No picture yet. Trying another display size...");
        cfg_.pixelW = z[0]; cfg_.pixelH = z[1]; cfg_.pointW = z[2]; cfg_.pointH = z[3];
        layoutOk_ = portsOk_ = finalOffer_ = false; deadline_ = now() + 20; sendDisplay(false); return; // the next offer starts the wait again
    }
}
void Session::layout(const Bytes& b) {
    if (b.size() < 0x14) throw Error("The Mac described its display in a way this app cannot read.");
    int w = rd16(&b[6]), h = rd16(&b[8]); uint32_t flags = rd32(&b[0x0e]);
    logf("layout: %dx%d pixels, %ux%u points, flags 0x%x, %u display(s)", w, h, rd16(&b[2]), rd16(&b[4]), flags, rd16(&b[0x12]));
    if (loginSwitch_) { loginSwitch_ = false; return; } // the physical display we were moved to, not ours
    sendPixelSetup();
    if (!(flags & 1)) { logf("not the virtual display yet"); return; }
    bool changed = w != streamW_ || h != streamH_;
    streamW_ = w; streamH_ = h; layoutOk_ = w > 0 && h > 0;
    if (sized_ && everPorts_ && changed && now() < loginUntil_) portsOk_ = true; // after a login no port message comes
    maybeOffer();
}
void Session::mediaReply(const Bytes& b) {
    int kind = b.size() >= 8 ? rd16(&b[0]) : 0;
    if (kind == 1 && b.size() >= 26) {
        if (!(rd32(&b[10]) & rd32(&b[16]) & 1)) throw Error("The Mac did not enable its video and sound streams.");
        audioPort_ = rd16(&b[8]); videoPort_ = rd16(&b[14]); portsOk_ = true;
        logf("media ports: sound %d, video %d", audioPort_, videoPort_);
        if (!everPorts_) { everPorts_ = true; startMedia(); }
        maybeOffer();
    } else if (kind == 2) {
        if (!offerOut_) return; // the answer sometimes comes twice
        offerOut_ = false; logf("offer accepted");
        if (!sized_) { // now the size that was asked for; it stops this stream and brings the next
            sized_ = true; layoutOk_ = portsOk_ = false; deadline_ = now() + 20;
            sendDisplay(false);
        } else maybeOffer();
    } else if (kind == 3 && b.size() >= 16) {
        uint32_t t = rd32(&b[8]), s = rd32(&b[12]); logf("media error %u/%u", t, s);
        if (t == 1 && s == 1) throw Error("Someone else is already connected to this Mac in High Performance mode.");
        throw Error("The Mac could not start its video stream (error " + std::to_string(t) + "/" + std::to_string(s) + ").");
    }
}
void Session::maybeOffer() {
    // One offer at a time, and never while a display change is outstanding: overlapping offers crash the Mac's WindowServer.
    if (!portsOk_ || !layoutOk_ || offerOut_) return;
    portsOk_ = false; offerOut_ = true; flushDecoder_ = true; finalOffer_ = sized_.load();
    status(sized_ ? "Starting video..." : "Negotiating video...");
    deadline_ = now() + 15; offeredAt_ = now(); videoCame_ = false;
    post(mediaOffer(id_, streamW_, streamH_));
}

// ---------------------------------------------------------------- input
static Bytes sealedPointer(int x, int y, int mask, int clicks) {
    Bytes b = {0x10, uint8_t(1 | std::clamp(clicks, 0, 7) << 1), 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255, uint8_t(mask)};
    put16(b, x); put16(b, y); return b;
}
void Session::pointer(int x, int y, int mask, int clicks) {
    if (mask) { post(sealedPointer(x, y, mask, clicks), 3); return; } // only a sealed one makes the Mac tell us about a drag of files
    Bytes b = {5, 0}; put16(b, x); put16(b, y); post(b, 1);
}
void Session::click(int x, int y, int mask, int clicks) {
    post(sealedPointer(x, y, mask, clicks), 2);
}
void Session::scroll(int x, int y, int dx, int dy) {
    Bytes b = {0x17, 0}; put16(b, 54); put16(b, 1); put16(b, 11);
    int d[3] = {dx, dy, 0};
    for (int v : d) put16(b, uint32_t(v / 10));
    for (int v : d) put32(b, uint32_t(v * 65536 / 10));
    for (int v : d) put32(b, uint32_t(v));
    put32(b, 0); put32(b, 0); put32(b, 0); put32(b, 2); put16(b, x); put16(b, y);
    post(b);
}
void Session::key(uint32_t sym, bool down) { Bytes b = {4, uint8_t(down), 0, 0}; put32(b, sym); post(b); }
void Session::sendClipboard(const std::string& s) {
    static const char name[] = "public.utf8-plain-text";
    Bytes a; put32(a, 1); put32(a, sizeof name - 1); put(a, name, sizeof name - 1); put32(a, 0); put32(a, 0);
    put32(a, uint32_t(s.size())); put(a, s.data(), s.size());
    // The Mac silently drops a finished zlib stream; it must end in a sync flush, as Apple's own do (tried on a real Mac).
    Bytes z = zlibPack(a), b = {0x1f, 0, 0, 0, 0, 0, 0, 0};
    put32(b, uint32_t(a.size())); put32(b, uint32_t(z.size())); put(b, z.data(), z.size());
    { std::lock_guard<std::mutex> l(om_); lastSent_ = s; }
    post(b);
}

// ---------------------------------------------------------------- picture and sound
SOCKET Session::udp(int port, int rcvbuf) {
    SOCKET s = socket(peer_.ss_family, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_storage me = local_, them = peer_;
    auto setPort = [&](sockaddr_storage& a) { (a.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&a)->sin6_port : reinterpret_cast<sockaddr_in*>(&a)->sin_port) = htons(u_short(port)); };
    setPort(me); setPort(them);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&rcvbuf), sizeof rcvbuf);
    BOOL off = FALSE; DWORD got; WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    if (bind(s, reinterpret_cast<sockaddr*>(&me), addrLen_)) {
        closesocket(s);
        throw Error("Another program on this PC is using UDP port " + std::to_string(port) + ", which the Mac needs for video and sound.");
    }
    connect(s, reinterpret_cast<sockaddr*>(&them), addrLen_); // only this Mac's packets are accepted
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
    return s;
}
void Session::startMedia() {
    // Bound here so a port conflict ends the session with a clear message.
    threads_.emplace_back([this] { try { videoLoop(); } catch (std::exception& e) { die(e.what()); } });
    threads_.emplace_back([this] { try { decodeLoop(); } catch (std::exception& e) { die(e.what()); } });
    threads_.emplace_back([this] { try { audioLoop(); } catch (std::exception& e) { die(e.what()); } });
}
static bool readable(SOCKET s, int us) { fd_set r; FD_ZERO(&r); FD_SET(s, &r); timeval tv{0, us}; return select(0, &r, nullptr, nullptr, &tv) > 0; }

void Session::videoLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    struct Sock { SOCKET s; ~Sock() { closesocket(s); } } sock{udp(videoPort_, 8 << 20)};
    SrtpReceiver rx(id_.videoIn); SrtcpSender tx(id_.videoOut);
    auto send = [&](Bytes b) { b = tx.seal(std::move(b)); ::send(sock.s, reinterpret_cast<char*>(b.data()), int(b.size()), 0); };
    Depacketizer depk; RateFeedback rate; uint32_t ssrc = 0; bool asked = false;
    double nextRr = 0, nextRate = 0, nextAsk = 0, streamAt = 0; int bad = 0;
    uint8_t buf[65536];
    while (!quit_ && !dead_) {
        readable(sock.s, 5000);
        for (int burst = 0; burst < 256; burst++) {
            int n = recv(sock.s, reinterpret_cast<char*>(buf), sizeof buf, 0);
            if (n <= 0) break;
            double at = now(); RtpPacket p;
            auto kind = rx.open(buf, n, p);
            if (kind == SrtpReceiver::Bad) { if (bad++ < 5) logf("video: dropped a packet that failed its check (%d bytes)", n); continue; }
            videoHeard_ = at;
            if (kind != SrtpReceiver::Rtp || p.type != 100) { if (kind == SrtpReceiver::Rtp && bad++ < 5) logf("video: payload type %d", p.type); continue; }
            if (p.ssrc != ssrc) { // each offer starts a stream of its own
                logf("video: stream %08x", p.ssrc); videoCame_ = true;
                ssrc = p.ssrc; depk = Depacketizer(); rate = RateFeedback(); streamAt = at; asked = false; nextAsk = at + 0.3; flushDecoder_ = true;
            }
            bytes_ += n; packets_++;
            rate.packet(p.ts, at);
            uint64_t lost = depk.lost; Picture pic;
            if (depk.push(p, at, pic)) {
                std::lock_guard<std::mutex> l(dm_);
                pics_.push_back(std::move(pic)); dcv_.notify_one();
            }
            lost_ += depk.lost - lost;
        }
        double t = now();
        if (wantKey_.exchange(false)) { depk.needKey(); nextAsk = 0; }
        if (t >= nextRr) { send(rtcpReceiverReport(id_.videoSsrc)); nextRr = t + 1; }
        if (rate.ready() && t >= nextRate) { send(rate.report(id_.videoSsrc, t)); nextRate = t + 0.05; }
        {
            std::vector<uint32_t> a; { std::lock_guard<std::mutex> l(am_); a.swap(acks_); }
            for (uint32_t ts : a) send(rtcpAck(id_.videoSsrc, ts));
        }
        if (ssrc && depk.waiting()) {
            if (t >= nextAsk) { // a refresh picture is far smaller than a keyframe, so try for that first
                if (depk.haveKey() && !asked) { send(rtcpRefresh(id_.videoSsrc, ssrc, streamW_, streamH_)); asked = true; }
                else send(rtcpPli(id_.videoSsrc, ssrc));
                nextAsk = t + (asked ? 0.25 : 0.5);
            }
        } else { asked = false; if (ssrc && nextAsk < t) nextAsk = 0; }
        double dl = deadline_;
        if (dl && t > dl) die(everPorts_ && !ssrc ? audioPackets_ || soundHeard_ ? "The Mac is sending sound but no picture, so the network is fine. On the Mac, turn Screen Sharing off and on again in System Settings > General > Sharing, or restart the Mac."
                                                  : "The Mac started its video stream, but none of it reached this PC. Allow MacView through Windows Firewall for UDP ports 5900 and 5901."
                                                  : "The Mac did not start its video stream in time.");
        if (streamAt && !dl && t - videoHeard_ > 48) die("The Mac stopped sending video.");
    }
}

void Session::decodeLoop() {
    std::unique_ptr<Decoder> dec;
    dec = std::make_unique<Decoder>(ren_.device(), ren_.adapter(), [this](FramePtr f) { ren_.submit(std::move(f)); });
    double failingSince = 0; int failures = 0;
    while (!quit_ && !dead_) {
        Picture p; size_t behind;
        {
            std::unique_lock<std::mutex> l(dm_);
            dcv_.wait_for(l, std::chrono::milliseconds(100), [&] { return quit_ || dead_ || !pics_.empty(); });
            if (pics_.empty()) continue;
            p = std::move(pics_.front()); pics_.pop_front(); behind = pics_.size();
            if (behind > 30) { pics_.clear(); wantKey_ = true; logf("decoder fell behind"); continue; }
        }
        if (p.key && flushDecoder_.exchange(false)) dec->flush();
        dec->setVisible(streamW_, streamH_);
        if (!dec->decode(p.data, p.ts, p.firstAt)) { logf("a picture failed to decode; asking for a keyframe"); wantKey_ = true;
            // A fault in the graphics driver spoils the decoder for good, and with no pictures to draw the renderer never finds out.
            if (!failures++) failingSince = now();
            if (ren_.deviceLost() || (failures >= 3 && now() - failingSince > 1)) { ren_.reportLost("while decoding"); return; }
            continue;
        }
        failures = 0;
        { std::lock_guard<std::mutex> l(am_); acks_.push_back(p.ts); }
        // The first stream is only the 1080p stand-in; wait for the one at the size asked for.
        if (!finalOffer_ || ren_.videoW != streamW_ || ren_.videoH != streamH_) continue;
        deadline_ = 0;
        if (!pictured_.exchange(true)) { logf("first picture"); ev_.firstPicture(); }
    }
}

void Session::audioLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    struct Sock { SOCKET s; ~Sock() { closesocket(s); } } sock{udp(audioPort_, 1 << 20)};
    SrtpReceiver rx(id_.audioIn); SrtcpSender tx(id_.audioOut);
    auto dec = std::make_unique<AacEld>(); uint32_t ssrc = 0; double nextRr = 0; int corrupt = 0;
    uint8_t buf[4096]; float pcm[960];
    while (!quit_ && !dead_) {
        readable(sock.s, 20000);
        for (;;) {
            int n = recv(sock.s, reinterpret_cast<char*>(buf), sizeof buf, 0);
            if (n <= 0) break;
            RtpPacket p;
            if (rx.open(buf, n, p) != SrtpReceiver::Rtp || p.type != 101 || !p.size) continue;
            if (p.ssrc != ssrc) { ssrc = p.ssrc; dec->reset(); logf("sound: stream %08x, %zu-byte units", ssrc, p.size); }
            audioPackets_++; soundHeard_ = true;
            if (!dec->decode(p.payload, p.size, pcm) && corrupt++ < 5) logf("sound: a unit of %zu bytes did not decode", p.size);
            if (pictured_) audio_.write(pcm, 480);
        }
        if (now() >= nextRr) { Bytes b = tx.seal(rtcpReceiverReport(id_.audioSsrc)); send(sock.s, reinterpret_cast<char*>(b.data()), int(b.size()), 0); nextRr = now() + 1; }
    }
}

MediaStats Session::takeStats() {
    MediaStats s; double t = now(), dt = std::max(0.001, t - statsAt_); statsAt_ = t;
    s.mbps = bytes_.exchange(0) * 8 / dt / 1e6; s.lost = lost_.exchange(0); s.packets = packets_.exchange(0); s.audioPackets = audioPackets_.exchange(0);
    return s;
}
