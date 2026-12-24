#include "media_proto.h"
#include "zlib_lite.h"
#include <algorithm>

// ---------------------------------------------------------------- offer
// The AVConference field values below are wire facts of Apple's viewer. They come from the
// zDesk project's notes and source (MIT, (c) 2026 Andrew Chen); see THIRD-PARTY.md.
namespace {
struct Proto {
    Bytes b;
    void varint(uint64_t v) { while (v >= 128) { put8(b, uint32_t(v) & 127 | 128); v >>= 7; } put8(b, uint32_t(v)); }
    Proto& num(int field, uint64_t v) { varint(uint64_t(field) << 3); varint(v); return *this; }
    Proto& blob(int field, const void* p, size_t n) { varint(uint64_t(field) << 3 | 2); varint(n); put(b, p, n); return *this; }
    Proto& text(int field, const char* s) { return blob(field, s, strlen(s)); }
    Proto& msg(int field, const Proto& m) { return blob(field, m.b.data(), m.b.size()); }
};
struct Entry { uint64_t a, b, c; };
void tail(Proto& p, bool video) {
    static const Entry entries[] = {
        {1, 299, 0}, {4074, 0, 16384}, {0, 75000000, 524288}, {0, 20000000, 98304}, {0, 40000000, 12288},
        {0, 60000000, 262144}, {16, 4100, 0}, {0, 100000000, 1048576}, {4, 6500, 0}, {0, 6000000, 131072}};
    auto add = [&](const Entry& e) { Proto m; m.num(1, e.a).num(2, e.b); if (e.c) m.num(3, e.c); p.msg(9, m); };
    p.text(6, "Viceroy 1.7.0").num(8, 0);
    if (video) add(entries[4]);
    for (int i = 0; i < 10; i++) if (!video || i != 4) add(entries[i]);
    p.num(13, video ? 17169649764516085760ull : 17169649764059066368ull).num(14, 2).num(16, 0);
}
Proto codec(int id, std::initializer_list<int> levels, const char* features, int last) {
    Proto c; c.num(1, id);
    for (int l : levels) c.msg(2, Proto().num(1, 1).num(2, l).num(3, 50115).num(4, 0));
    c.text(3, features).num(4, last);
    return c;
}
Bytes audioBlob(uint32_t ssrc) {
    Proto s; s.num(1, ssrc).num(2, 0).num(3, 0).num(4, 0x5E7F).num(5, 0).num(6, 0);
    Proto p; p.num(1, 1).num(2, 1).msg(3, s); tail(p, false);
    return p.b;
}
Bytes videoBlob(uint32_t ssrc, int w, int h) {
    Proto s; s.num(1, ssrc).num(2, 0);
    s.msg(3, codec(123, {1, 2, 1, 2}, "FLS;MS:-1;LF:-1;LTR;CABAC;POS:0;EOD:1;HTS:2;RR:3;AR:4/3,5/8;XR:4/3,5/8;", 1));
    s.msg(3, codec(100, {1, 2}, "FLS;LF:-1;POS:5;EOD:1;HTS:2;RR:3;POSE:4;AR:4/3,5/8;XR:4/3,5/8;", 14));
    // Field 6 is tiles per frame: 1 asks for whole pictures instead of four strips to stitch.
    s.num(4, w).num(5, h).num(6, 1).num(7, 1).num(8, 63).num(9, 1).num(12, 1);
    Proto p; p.num(1, 1).num(2, 1).msg(5, s); tail(p, true);
    return p.b;
}
void plistMark(Bytes& o, int kind, size_t n) {
    if (n < 15) put8(o, uint32_t(kind | n));
    else if (n < 256) { put8(o, kind | 15); put8(o, 0x10); put8(o, uint32_t(n)); }
    else { put8(o, kind | 15); put8(o, 0x11); put16(o, uint32_t(n)); }
}
Bytes plist(int mode, const Bytes& blob, const std::string& callId) {
    static const uint8_t endpoint[] = "\x08\x00\x10\x01\x1a\x0dVirtualMac2,1\x22\x08" "2215.5.1\x2a\x05" "25G83";
    static const char* keys[] = {"avcMediaStreamOptionRemoteEndpointInfo", "avcMediaStreamNegotiatorMode",
                                 "avcMediaStreamNegotiatorMediaBlob", "avcMediaStreamOptionCallID"};
    Bytes o, z = zlibStore(blob); std::vector<size_t> at;
    put(o, "bplist00", 8);
    at.push_back(o.size()); put8(o, 0xd4); for (int i = 1; i <= 8; i++) put8(o, i);
    for (auto k : keys) { at.push_back(o.size()); plistMark(o, 0x50, strlen(k)); put(o, k, strlen(k)); }
    at.push_back(o.size()); plistMark(o, 0x40, sizeof endpoint - 1); put(o, endpoint, sizeof endpoint - 1);
    at.push_back(o.size()); put8(o, 0x10); put8(o, mode);
    at.push_back(o.size()); plistMark(o, 0x40, z.size()); put(o, z.data(), z.size());
    at.push_back(o.size()); plistMark(o, 0x50, callId.size()); put(o, callId.data(), callId.size());
    size_t table = o.size();
    for (size_t a : at) put16(o, uint32_t(a));
    const uint8_t sizes[8] = {0, 0, 0, 0, 0, 0, 2, 1}; put(o, sizes, 8);
    put64(o, at.size()); put64(o, 0); put64(o, table);
    return o;
}
}

MediaIdentity MediaIdentity::create() {
    MediaIdentity m; randomBytes(&m, sizeof m);
    m.uuid[6] = m.uuid[6] & 15 | 0x40; m.uuid[8] = m.uuid[8] & 63 | 0x80;
    return m;
}
Bytes mediaOffer(const MediaIdentity& id, int w, int h) {
    char call[37]; const uint8_t* u = id.uuid;
    snprintf(call, sizeof call, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    Bytes a = plist(8, audioBlob(id.audioSsrc), call), v = plist(7, videoBlob(id.videoSsrc, w, h), call), m;
    put8(m, 0x1c); put8(m, 0); put16(m, 0); put16(m, 3);
    put32(m, 0x5); // 60 fps, and leave the pointer out of the picture: it is drawn locally
    put16(m, uint32_t(a.size())); put16(m, uint32_t(v.size())); put16(m, 0); put32(m, 0);
    put(m, id.uuid, 16);
    put(m, id.audioOut.data(), 46); put(m, id.audioIn.data(), 46); put(m, a.data(), a.size());
    put(m, id.videoOut.data(), 46); put(m, id.videoIn.data(), 46); put(m, v.data(), v.size());
    wr16(&m[2], uint32_t(m.size() - 4));
    return m;
}

// ---------------------------------------------------------------- SRTP
SrtpKeys::SrtpKeys(const MasterKey& k, uint8_t label) {
    Aes master(k.data(), 32);
    auto derive = [&](uint8_t l, size_t n) {
        Bytes out((n + 15) / 16 * 16);
        for (size_t i = 0; i < out.size(); i += 16) {
            memcpy(&out[i], k.data() + 32, 14);
            out[i + 7] ^= l; wr16(&out[i + 14], uint32_t(i / 16));
        }
        master.encrypt(out.data(), out.size());
        out.resize(n); return out;
    };
    cipherKey = derive(label, 32); authKey = derive(label + 1, 20);
    Bytes s = derive(label + 2, 14); memcpy(salt, s.data(), 14);
    aes_ = std::make_unique<Aes>(cipherKey.data(), 32);
    mac_ = std::make_unique<HmacSha1>(authKey.data(), 20);
}
void SrtpKeys::crypt(uint32_t ssrc, uint64_t index, uint8_t* p, size_t n) {
    if (!n) return;
    uint8_t iv[16] = {}; memcpy(iv, salt, 14);
    for (int i = 0; i < 4; i++) iv[4 + i] ^= uint8_t(ssrc >> (24 - 8 * i));
    for (int i = 0; i < 6; i++) iv[8 + i] ^= uint8_t(index >> (40 - 8 * i));
    stream_.resize((n + 15) / 16 * 16);
    for (size_t i = 0; i < stream_.size(); i += 16) { memcpy(&stream_[i], iv, 14); wr16(&stream_[i + 14], uint32_t(i / 16)); }
    aes_->encrypt(stream_.data(), stream_.size());
    for (size_t i = 0; i < n; i++) p[i] ^= stream_[i];
}
SrtpReceiver::Result SrtpReceiver::open(uint8_t* p, size_t n, RtpPacket& r) {
    if (n < 22 || p[0] >> 6 != 2) return Bad;
    if (p[1] >= 192 && p[1] <= 207) { // SRTCP: authenticated for liveness only
        auto t = rtcp_.tag(p, n - 10);
        return memcmp(t.data(), p + n - 10, 10) ? Bad : Rtcp;
    }
    size_t at = 12 + 4 * (p[0] & 15), end = n - 10;
    r.refresh = false;
    if (p[0] & 16) {
        if (end < at + 4) return Bad;
        uint16_t profile = rd16(p + at);
        r.refresh = (profile & ~0x30) == 0x9301 && (profile & 0x20);
        at += 4 + 4 * size_t(rd16(p + at + 2));
    }
    if (at > end) return Bad;
    r.marker = p[1] >> 7; r.type = p[1] & 127; r.seq = rd16(p + 2); r.ts = rd32(p + 4); r.ssrc = rd32(p + 8);
    auto it = last_.find(r.ssrc);
    uint64_t index = r.seq;
    if (it != last_.end()) { // the index nearest the last one with these low 16 bits
        int64_t guess = int64_t(it->second) + int16_t(uint16_t(r.seq - uint16_t(it->second)));
        if (guess < 0) return Bad;
        index = uint64_t(guess);
    }
    uint8_t roc[4]; wr32(roc, uint32_t(index >> 16));
    auto t = rtp_.tag(p, end, roc, 4);
    if (memcmp(t.data(), p + end, 10)) return Bad;
    if (it != last_.end() && index <= it->second) return Bad; // duplicate or overtaken
    if (last_.size() > 16 && it == last_.end()) last_.clear();
    last_[r.ssrc] = index;
    rtp_.crypt(r.ssrc, index, p + at, end - at);
    r.payload = p + at; r.size = end - at;
    if (p[0] & 32 && r.size && p[end - 1] <= r.size) r.size -= p[end - 1];
    return Rtp;
}
Bytes SrtcpSender::seal(Bytes b) {
    keys_.crypt(rd32(&b[4]), index_, &b[8], b.size() - 8);
    put32(b, 0x80000000u | index_);
    index_ = (index_ + 1) & 0x7fffffff;
    auto t = keys_.tag(b.data(), b.size()); put(b, t.data(), 10);
    return b;
}

// ---------------------------------------------------------------- RTCP
static Bytes rtcp(uint8_t first, uint8_t type, std::initializer_list<uint32_t> words) {
    Bytes b; put8(b, first); put8(b, type); put16(b, uint32_t(words.size()));
    for (uint32_t w : words) put32(b, w);
    return b;
}
Bytes rtcpReceiverReport(uint32_t s) { return rtcp(0x80, 201, {s}); }
Bytes rtcpPli(uint32_t s, uint32_t m) { return rtcp(0x81, 206, {s, m}); }
Bytes rtcpRefresh(uint32_t s, uint32_t m, int w, int h) { return rtcp(0x82, 206, {s, m, uint32_t(w) << 16 | uint32_t(h)}); }
Bytes rtcpAck(uint32_t s, uint32_t ts) { return rtcp(0x80, 204, {s, 5, ts}); }

void RateFeedback::packet(uint32_t ts, double at) {
    received_++;
    if (!any_) { any_ = true; prevTs_ = ts; firstAt_ = at; }
    else if (int32_t step = int32_t(ts - prevTs_); step > 0) { // first packet of a new picture
        prevTs_ = ts; ticks_ += step;
        double lag = at - firstAt_ - ticks_ / 24000;
        if (lag - shortAvg_ > 30 || longAvg_ - lag > 30) { firstAt_ = at; ticks_ = shortAvg_ = longAvg_ = delay_ = 0; }
        else {
            longAvg_ = 0.9999 * longAvg_ + 0.0001 * lag; shortAvg_ = 0.9 * shortAvg_ + 0.1 * lag;
            delay_ = shortAvg_ - longAvg_;
            if (delay_ < 0) { longAvg_ = shortAvg_; delay_ = 0; }
        }
    }
    lastTs_ = ts; lastAt_ = at;
}
Bytes RateFeedback::report(uint32_t ssrc, double at) const {
    Bytes b = {0x80, 204, 0, 7};
    put32(b, ssrc); put(b, "RCTL", 4); put32(b, 0x85000004);
    put16(b, lastTs_ >> 8); put32(b, 0);
    put16(b, uint32_t(std::clamp((at - lastAt_) * 1000, 0.0, 65535.0)));
    put16(b, uint32_t(uint64_t(at * 1024)));
    put16(b, uint32_t(std::min(delay_ * 8192, 65535.0)));
    put16(b, received_ & 0xfff); put16(b, 60000);
    return b;
}

// ---------------------------------------------------------------- HEVC
void Depacketizer::reset(uint32_t ts, double at) {
    cur_ = Picture{}; cur_.ts = ts; cur_.firstAt = at;
    damaged_ = inFragment_ = refresh_ = false;
}
void Depacketizer::nal(const uint8_t* p, size_t n) {
    if (n < 2) { damaged_ = true; return; }
    int type = p[0] >> 1 & 63;
    if (type >= 16 && type <= 21) cur_.key = true;
    static const uint8_t start[] = {0, 0, 0, 1};
    put(cur_.data, start, 4); put(cur_.data, p, n);
}
bool Depacketizer::push(const RtpPacket& p, double at, Picture& out) {
    bool gap = any_ && p.seq != next_;
    if (gap) lost += uint16_t(p.seq - next_);
    if (!any_ || p.ts != cur_.ts || (cur_.data.empty() && !damaged_)) {
        // Moving to a new timestamp with a picture still open means its last packet was lost.
        bool open = any_ && p.ts != cur_.ts && !cur_.data.empty();
        reset(p.ts, at);
        if (gap || open) waiting_ = true;
    }
    any_ = true; next_ = uint16_t(p.seq + 1);
    // A gap may have eaten the start of this picture as well as the end of the last one.
    if (gap) { damaged_ = true; waiting_ = true; }
    refresh_ |= p.refresh;
    if (!damaged_) {
        const uint8_t* d = p.payload; size_t n = p.size;
        int type = n > 2 ? d[0] >> 1 & 63 : -1;
        if (type < 0) damaged_ = true;
        else if (type == 48) {
            for (d += 2, n -= 2; n >= 2;) {
                size_t len = rd16(d); d += 2; n -= 2;
                if (len > n || !len) { damaged_ = true; break; }
                nal(d, len); d += len; n -= len;
            }
        } else if (type == 49) {
            uint8_t fu = d[2];
            if (fu & 0x80) {
                uint8_t head[2] = {uint8_t(d[0] & 0x81 | (fu & 63) << 1), d[1]};
                nal(head, 2); inFragment_ = true;
            }
            if (!inFragment_) damaged_ = true; else put(cur_.data, d + 3, n - 3);
            if (fu & 0x40) inFragment_ = false;
        } else nal(d, n);
    }
    if (!p.marker) return false;
    bool whole = !damaged_ && !inFragment_ && !cur_.data.empty();
    bool usable = whole && (cur_.key || (haveKey_ && (!waiting_ || refresh_)));
    if (!whole) waiting_ = true;
    if (usable) { waiting_ = false; if (cur_.key) haveKey_ = true; out = std::move(cur_); out.doneAt = at; }
    reset(p.ts, at);
    return usable;
}
