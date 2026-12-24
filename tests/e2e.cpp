// A simulated Mac on 127.0.0.2 and the app's real session, decoder and renderer against it.
#include "eld_enc.h"
#include "../src/session.h"
#include "../src/zlib_lite.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <random>
static int fails = 0; static std::mutex pm;
static void check(bool ok, const char* what) { std::lock_guard<std::mutex> l(pm); printf("%s  %s\n", ok ? "ok  " : "FAIL", what); fflush(stdout); if (!ok) fails++; }
static void must(HRESULT h, const char* w) { if (FAILED(h)) { printf("setup: %s 0x%08lx\n", w, h); throw Error(w); } }

struct Clip { std::vector<Bytes> au; bool is444 = false; };
static const int kBars[4][3] = {{235, 128, 128}, {63, 102, 240}, {173, 42, 26}, {32, 240, 118}}; // limited BT.709 white, red, green, blue
static const uint8_t kBarsRgb[4][3] = {{255, 255, 255}, {255, 0, 0}, {0, 255, 0}, {0, 0, 255}};
static Clip makeClip(int W, int H, int frames, bool want444) {
    Clip clip; clip.is444 = want444; wchar_t path[MAX_PATH]; GetTempPathW(MAX_PATH, path); wcscat_s(path, want444 ? L"macview_test444.mp4" : L"macview_test.mp4");
    Com<IMFAttributes> at; MFCreateAttributes(&at, 2); at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1); at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, 1);
    { Com<IMFSinkWriter> sw; must(MFCreateSinkWriterFromURL(path, nullptr, at.Get(), &sw), "sink writer");
    auto type = [&](GUID sub) { Com<IMFMediaType> t; MFCreateMediaType(&t); t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, sub); MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, W, H); MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, 60, 1); MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1); t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); return t; };
    auto o = type(MFVideoFormat_HEVC); o->SetUINT32(MF_MT_AVG_BITRATE, 50000000); o->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, 60);
    if (want444) o->SetUINT32(MF_MT_VIDEO_PROFILE, eAVEncH265VProfile_Main_444_8);
    DWORD s; must(sw->AddStream(o.Get(), &s), "add stream"); must(sw->SetInputMediaType(s, type(want444 ? MFVideoFormat_AYUV : MFVideoFormat_NV12).Get(), nullptr), want444 ? "4:4:4 input" : "input"); must(sw->BeginWriting(), "begin");
    DWORD size = want444 ? W * H * 4 : W * H * 3 / 2;
    for (int f = 0; f < frames; f++) {
        Com<IMFMediaBuffer> b; MFCreateMemoryBuffer(size, &b); BYTE* p; b->Lock(&p, nullptr, nullptr); int sweep = f * 16 % W;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { // still bars above, a texture sweeping sideways below
            const int* c = kBars[x * 4 / W]; int Y = c[0], U = c[1], V = c[2]; if (y > H / 2) { Y = 40 + ((x + sweep) * 7 ^ y * 3) % 180; U = V = 128; }
            if (want444) { BYTE* q = p + (y * W + x) * 4; q[0] = BYTE(V); q[1] = BYTE(U); q[2] = BYTE(Y); q[3] = 255; }
            else { p[y * W + x] = BYTE(Y); if (!(x & 1) && !(y & 1)) { BYTE* q = p + W * H + y / 2 * W + x; q[0] = BYTE(U); q[1] = BYTE(V); } }
        }
        b->Unlock(); b->SetCurrentLength(size); Com<IMFSample> sm; MFCreateSample(&sm); sm->AddBuffer(b.Get()); sm->SetSampleTime(f * 10000000LL / 60); sm->SetSampleDuration(10000000 / 60); must(sw->WriteSample(s, sm.Get()), "write");
    }
    must(sw->Finalize(), "finalize"); }
    Com<IMFSourceReader> r; must(MFCreateSourceReaderFromURL(path, nullptr, &r), "reader"); Com<IMFMediaType> nt; r->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &nt); r->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, nt.Get());
    UINT32 hn = 0; Bytes head; if (SUCCEEDED(nt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &hn))) { head.resize(hn); nt->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, head.data(), hn, nullptr); }
    for (;;) { DWORD fl; Com<IMFSample> sm; if (FAILED(r->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &fl, nullptr, &sm)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) break; if (!sm) continue;
        Com<IMFMediaBuffer> b; sm->ConvertToContiguousBuffer(&b); BYTE* p; DWORD n; b->Lock(&p, nullptr, &n); Bytes a(p, p + n); b->Unlock(); UINT32 key = 0; sm->GetUINT32(MFSampleExtension_CleanPoint, &key); if (key) a.insert(a.begin(), head.begin(), head.end()); clip.au.push_back(a); }
    r.Reset(); DeleteFileW(path); return clip;
}
static std::vector<Bytes> split(const Bytes& a) { std::vector<Bytes> v; size_t i = 0, s = 0; bool in = false; for (; i + 3 <= a.size(); i++) if (!a[i] && !a[i + 1] && a[i + 2] == 1) { if (in) { size_t e = i; while (e > s && !a[e - 1]) e--; v.emplace_back(a.begin() + s, a.begin() + e); } s = i + 3; in = true; i += 2; } if (in) v.emplace_back(a.begin() + s, a.end()); return v; }

struct FakeMac {
    Clip& clip; int W, H; SOCKET ls, c = INVALID_SOCKET; std::unique_ptr<Aes> rx, tx, ecb; uint32_t rs = 0, ts = 0; Bytes buf; size_t at = 0; std::mutex wm;
    std::atomic<bool> left{false}, stop{false}, stream{false}, key{false}; std::atomic<int> dropNext{0}, refreshes{0}, plis{0}, rctl{0}, acks{0}, reports{0}, jitterMs{0}; std::atomic<int> offers{0};
    MasterKey vIn, vOut, aIn, aOut; std::atomic<uint32_t> gen{0}; std::vector<std::thread> th; std::mutex sm; std::vector<Bytes> seen; std::string clipText; uint32_t offer = 0; bool macDrag = false; std::atomic<int> taken{0}; Bytes gotFile; std::string gotName; std::atomic<int> uploads{0}; size_t fetchSize = 60 << 20; static uint8_t pattern(size_t i) { return uint8_t(i * 31 + (i >> 13)); }
    FakeMac(Clip& cl, int w, int h) : clip(cl), W(w), H(h) {
        ls = socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(5999); inet_pton(AF_INET, "127.0.0.2", &a.sin_addr);
        if (bind(ls, (sockaddr*)&a, sizeof a) || listen(ls, 1)) throw Error("cannot listen on 127.0.0.2:5999");
        th.emplace_back([this] { try { run(); } catch (std::exception& e) { if (!stop) { printf("fake mac: %s\n", e.what()); fflush(stdout); } } left = true; });
    }
    ~FakeMac() { stop = true; closesocket(ls); if (c != INVALID_SOCKET) closesocket(c); th[0].join(); for (size_t i = 1; i < th.size(); i++) th[i].join(); }
    void rawRecv(uint8_t* p, size_t n) { while (n) { int r = recv(c, (char*)p, int(n), 0); if (r <= 0) throw Error("viewer left"); p += r; n -= r; } }
    Bytes need(size_t n) {
        while (buf.size() - at < n) { if (!rx) { size_t w = n - (buf.size() - at), o = buf.size(); buf.resize(o + w); rawRecv(&buf[o], w); continue; }
            uint8_t h[2]; rawRecv(h, 2); Bytes r(rd16(h)); rawRecv(r.data(), r.size()); rx->decrypt(r.data(), r.size()); uint8_t s[4]; wr32(s, rs++); auto t = sha1(s, 4, r.data(), r.size() - 20); if (memcmp(t.data(), &r[r.size() - 20], 20)) throw Error("bad record integrity"); buf.insert(buf.end(), r.begin() + 2, r.begin() + 2 + rd16(r.data())); }
        Bytes b(buf.begin() + at, buf.begin() + at + n); at += n; return b;
    }
    void sendAll(const Bytes& b) { size_t o = 0; while (o < b.size()) { int r = ::send(c, (char*)&b[o], int(b.size() - o), 0); if (r <= 0) throw Error("send"); o += r; } }
    void msg(const Bytes& m) { std::lock_guard<std::mutex> l(wm); if (!tx) { sendAll(m); return; } for (size_t o = 0; o < m.size();) { size_t n = std::min<size_t>(m.size() - o, 1000); Bytes p; put16(p, uint32_t(n)); put(p, &m[o], n); p.resize((p.size() + 35) / 16 * 16 - 20); uint8_t s[4]; wr32(s, ts++); auto t = sha1(s, 4, p.data(), p.size()); put(p, t.data(), 20); tx->encrypt(p.data(), p.size()); Bytes w; put16(w, uint32_t(p.size())); put(w, p.data(), p.size()); sendAll(w); o += n; } }
    void rect(uint32_t enc, const Bytes& body, int x = 0, int y = 0, int w = 0, int h = 0) { Bytes m = {0, 0, 0, 1}; put16(m, x); put16(m, y); put16(m, w); put16(m, h); put32(m, enc); put(m, body.data(), body.size()); msg(m); }
    void layout(int w, int h, int pw, int ph) { Bytes b; put16(b, 0x14 + 0x38); put16(b, 5); put16(b, pw); put16(b, ph); put16(b, w); put16(b, h); put32(b, 7); put32(b, 5); put16(b, 1); b.resize(b.size() + 0x38); rect(0x451, b); }
    void ports() { Bytes b; put16(b, 36); put16(b, 1); put16(b, 1); put32(b, 0); for (int p : {5900, 5901}) { put16(b, p); put32(b, 1); } b.resize(38); rect(1010, b); }
    void note(Bytes b) { std::lock_guard<std::mutex> l(sm); seen.push_back(std::move(b)); }
    void run() {
        c = accept(ls, nullptr, nullptr); if (c == INVALID_SOCKET) return; Bytes v = {'R', 'F', 'B', ' ', '0', '0', '3', '.', '8', '8', '9', '\n'}; sendAll(v); check(need(12) == v, "viewer answers RFB 003.889");
        sendAll({4, 30, 33, 36, 35}); check(need(1)[0] == 30, "picks macOS account sign-in");
        std::mt19937 rng(1); Bytes prime(512); for (auto& x : prime) x = uint8_t(rng()); prime[0] |= 0x80; prime[511] |= 1; Bytes priv(64); randomBytes(priv.data(), 64); Bytes pub = modExp({5}, priv, prime);
        Bytes k; put16(k, 5); put16(k, 512); put(k, prime.data(), 512); put(k, pub.data(), 512); sendAll(k);
        Bytes cred = need(128), theirs = need(512); Key16 wrap = md5(modExp(theirs, priv, prime)); Aes(wrap.data(), 16).decrypt(cred.data(), 128);
        bool good = !strcmp((char*)&cred[0], "tester") && !strcmp((char*)&cred[64], "correct horse"); Bytes res; put32(res, good ? 0 : 1); sendAll(res); if (!good) { printf("      refused test login: user \"%.20s\", password of %zu bytes\n", (char*)&cred[0], strnlen((char*)&cred[64], 64)); need(1); return; }
        check(need(1)[0] == 0x81, "asks for Apple's extended init"); Bytes si; put16(si, 1920); put16(si, 1080); si.resize(20); Bytes nm; put16(nm, 0); put32(nm, 0x52); for (int b : {0xbf, 0xf6, 0xe7, 0x2f, 0xec}) put8(nm, b); nm.resize(22); put(nm, "Fake Mac", 8); put32(si, uint32_t(nm.size())); put(si, nm.data(), nm.size()); sendAll(si);
        Bytes vi = need(66); check(vi[0] == 0x21 && rd16(&vi[2]) == 62, "ViewerInfo"); check(need(4) == Bytes({10, 0, 0, 1}), "SetMode control"); check(need(8)[0] == 0x15, "AutoPasteboard"); check(need(12) == Bytes({0x12, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1}) && need(8)[3] == 2, "asks for encryption");
        msg({0x14, 0, 0, 4, 0, 1, 0, 9}); Bytes kv(32); randomBytes(kv.data(), 32); Bytes w = kv; Aes(wrap.data(), 16).encrypt(w.data(), 32); Bytes rk; put32(rk, 1); put(rk, w.data(), 32); rect(0x44f, rk); rx = std::make_unique<Aes>(&kv[0], 16, &kv[16]); tx = std::make_unique<Aes>(&kv[0], 16, &kv[16]); ecb = std::make_unique<Aes>(&kv[0], 16);
        int configs = 0; bool named = false;
        while (!stop) {
            uint8_t t = need(1)[0];
            if (t == 0) need(19); else if (t == 2) { int n = rd16(&need(3)[1]); Bytes e = need(4 * n); check(rd32(&e[0]) == 1010, "media stream listed first"); if (!named) { named = true; ports(); } }
            else if (t == 3) need(9); else if (t == 9) need(15); else if (t == 0x15) need(7); else if (t == 0x0b) { need(7); std::string s = "from the Mac"; Bytes a; put32(a, 1); put32(a, 22); put(a, "public.utf8-plain-text", 22); put32(a, 0); put32(a, 0); put32(a, uint32_t(s.size())); put(a, s.data(), s.size()); Bytes z = zlibStore(a), m = {0x1f, 0, 0, 0, 0, 0, 0, 0}; put32(m, uint32_t(a.size())); put32(m, uint32_t(z.size())); put(m, z.data(), z.size()); msg(m); }
            else if (t == 4) { Bytes b = need(7); b.insert(b.begin(), 4); note(b); } else if (t == 5) { Bytes b = need(5); b.insert(b.begin(), 5); note(b); }
            else if (t == 0x10) { Bytes b = need(17); ecb->decrypt(&b[1], 16); b.insert(b.begin(), 0x10); note(b);
                if (offer && !b[13]) { Bytes m = {0x1e, 0, 0, 0}; put32(m, offer); std::string d = "/Users/tester/Desktop"; put32(m, uint32_t(d.size())); put(m, d.data(), d.size()); msg(m); offer = 0; }
                else if (!offer && b[13] == 1 && b[1] == 3 && !macDrag && rd16(&b[16]) > H / 2) { macDrag = true; } // pressed on "a file"
                else if (macDrag && b[13] == 1) { Bytes m = dragOffer(1, {L"C:\\hello.bin"}); msg(m); macDrag = false; } }
            else if (t == 0x20) { Bytes h = need(15); Bytes z = need(rd32(&h[11])); if (z.empty()) { if (!offer) taken++; offer = 0; } else { auto p = dragPaths(zlibInflate(z.data(), z.size(), rd32(&h[7]))); check(p.size() == 1, "the drag names its file"); offer = rd32(&h[3]); } }
            else if (t == 0x22) { Bytes h = need(5); Bytes b = need(rd32(&h[1])); int cmd = rd16(&b[2]); uint32_t id = rd32(&b[4]); auto reply = [&](int c2, const Bytes& f) { Bytes m = {0x22, 0}; put32(m, uint32_t(f.size() + 8)); put16(m, 1); put16(m, c2); put32(m, id); put(m, f.data(), f.size()); msg(m); };
                if (cmd == 101) { gotFile.clear(); gotName.assign(b.begin() + 112, b.end() - 1); } else if (cmd == 102) gotFile.insert(gotFile.end(), b.begin() + 12, b.end()); else if (cmd == 104) { Bytes f; put16(f, 0); put16(f, uint32_t(gotName.size())); put(f, gotName.c_str(), gotName.size() + 1); uploads++; reply(200, f); }
                else if (cmd == 1) { if (th.size() > 3) continue; size_t n = fetchSize; th.emplace_back([this, id, n] { try { auto say = [&](int c2, const Bytes& f) { Bytes m = {0x22, 0}; put32(m, uint32_t(f.size() + 8)); put16(m, 1); put16(m, c2); put32(m, id); put(m, f.data(), f.size()); msg(m); };
                    Bytes f; put32(f, 1); put32(f, 0); put64(f, n); put64(f, n); put64(f, 1); put64(f, 0); put64(f, 0); put32(f, 0); say(100, f); Bytes i = {1}; i.resize(42); put64(i, n); i.resize(92); put16(i, 0); put16(i, 0x81a4); put32(i, 0x7e); put16(i, 9); put16(i, 0); put(i, "hello.bin", 10); say(101, i);
                    for (size_t o = 0; o < n && !stop; o += 65536) { size_t k = std::min<size_t>(65536, n - o); Bytes d; put32(d, uint32_t(k)); for (size_t q = 0; q < k; q++) d.push_back(pattern(o + q)); say(102, d); } say(104, Bytes(4)); } catch (Error&) {} }); } } else if (t == 0x17) { Bytes b = need(57); b.insert(b.begin(), 0x17); note(b); }
            else if (t == 0x1f) { Bytes h = need(15); Bytes z = need(rd32(&h[11])); if (z.size() < 4 || memcmp(&z[z.size() - 4], "\0\0\xff\xff", 4)) continue; /* as a real Mac does */ Bytes a = zlibInflate(z.data(), z.size(), rd32(&h[7])); std::lock_guard<std::mutex> l(sm); clipText.assign(a.begin() + 42, a.end()); }
            else if (t == 0x1d) { Bytes h = need(3); Bytes b = need(rd16(&h[1])); configs++; const uint8_t* d = &b[8]; int pw = rd32(d + 0x9c), ph = rd32(d + 0xa0), sw = rd32(d + 0xa4), sh = rd32(d + 0xa8); double hz; uint64_t u = uint64_t(rd32(d + 0xac)) << 32 | rd32(d + 0xb0); memcpy(&hz, &u, 8);
                if (configs == 1) check(b.size() == 304 && rd16(d) == 296 && pw == 3840 && sw == 1920 && !rd32(d + 0x7a) && hz == 60 && rd16(d + 0x9a) == 5, "opens with Apple's standard display"); else check(pw == W && ph == H && rd32(d + 0x7a) == 1, "then asks for the chosen size");
                stream = false; Sleep(100); layout(pw, ph, sw, sh); if (configs > 1) { Sleep(200); ports(); } }
            else if (t == 0x1c) { Bytes h = need(3); Bytes b = need(rd16(&h[1])); check(!stream && rd16(&b[0]) == 3 && rd32(&b[2]) == 5, "media offer"); int al = rd16(&b[6]), vl = rd16(&b[8]); size_t v0 = 0x7c + al; check(b.size() == v0 + 92 + vl && !memcmp(&b[0x7c], "bplist00", 8) && !memcmp(&b[v0 + 92], "bplist00", 8), "offer lengths add up");
                memcpy(aIn.data(), &b[0x20], 46); memcpy(aOut.data(), &b[0x4e], 46); memcpy(vIn.data(), &b[v0], 46); memcpy(vOut.data(), &b[v0 + 46], 46); offers++; Bytes r; put16(r, 18 + 8); put16(r, 2); put16(r, 1); put32(r, 0); put16(r, 4); put16(r, 4); put16(r, 0); put32(r, 0); r.resize(28); rect(1010, r);
                gen++; stream = true; if (th.size() == 1) { th.emplace_back([this] { video(); }); th.emplace_back([this] { sound(); }); } }
            else { check(false, ("known message, got " + std::to_string(t)).c_str()); return; }
        }
    }
    SOCKET udp(int port) { SOCKET s = socket(AF_INET, SOCK_DGRAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(u_short(port)); inet_pton(AF_INET, "127.0.0.2", &a.sin_addr); bind(s, (sockaddr*)&a, sizeof a); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr); connect(s, (sockaddr*)&a, sizeof a); u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); int z = 8 << 20; setsockopt(s, SOL_SOCKET, SO_SNDBUF, (char*)&z, 4); return s; }
    static void rtp(SOCKET s, SrtpKeys& k, int pt, bool m, uint32_t& idx, uint32_t ts, uint32_t ssrc, const uint8_t* a, size_t an, const uint8_t* b, size_t bn, bool drop) {
        Bytes p = {uint8_t(pt == 100 ? 0x90 : 0x80), uint8_t(pt | m << 7)}; put16(p, idx); put32(p, ts); put32(p, ssrc); if (pt == 100) { put32(p, 0x93010001); put32(p, 0); } size_t h = p.size(); put(p, a, an); put(p, b, bn); k.crypt(ssrc, idx, &p[h], p.size() - h); uint8_t roc[4]; wr32(roc, idx >> 16); auto t = k.tag(p.data(), p.size(), roc, 4); put(p, t.data(), 10); idx++; if (!drop) ::send(s, (char*)p.data(), int(p.size()), 0); }
    void video() {
        SOCKET s = udp(5901); uint32_t g = 0, ssrc = 0, idx = 0; std::unique_ptr<SrtpKeys> k, ck; size_t f = 0; double next = now(), t0 = now(); std::mt19937 rng(3); HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS); uint32_t tick = 0;
        while (!stop) {
            next += 1.0 / 60; double left = next + (jitterMs ? rng() % (jitterMs * 1000) / 1e6 : 0) - now(); if (left > 0) { LARGE_INTEGER q; q.QuadPart = -LONGLONG(left * 1e7); SetWaitableTimer(tm, &q, 0, nullptr, nullptr, FALSE); WaitForSingleObject(tm, 100); }
            uint8_t b[2048]; int n; while ((n = recv(s, (char*)b, sizeof b, 0)) > 0 && ck) { auto t = ck->tag(b, n - 10); if (memcmp(t.data(), b + n - 10, 10)) { check(false, "viewer's reports authenticate"); continue; } uint32_t ix = rd32(b + n - 14) & 0x7fffffff; ck->crypt(rd32(b + 4), ix, b + 8, n - 22); if (b[1] == 201) reports++; else if (b[1] == 204) (!memcmp(b + 8, "RCTL", 4) ? rctl : acks)++; else if (b[1] == 206) { ((b[0] & 31) == 1 ? plis : refreshes)++; key = true; } }
            tick++; if (!stream) continue; if (g != gen) { g = gen; ssrc = 0x1000 + g; idx = 65000; k = std::make_unique<SrtpKeys>(vOut, 0); ck = std::make_unique<SrtpKeys>(vIn, 3); f = 0; }
            if (key.exchange(false)) f = 0; auto nals = split(clip.au[f % clip.au.size()]); f++; uint32_t ts = 5000 + uint32_t(next * 24000);
            for (size_t i = 0; i < nals.size(); i++) { auto& u = nals[i]; bool last = i + 1 == nals.size(); auto drop = [&] { return dropNext > 0 && dropNext-- > 0; };
                if (u.size() <= 1200) rtp(s, *k, 100, last, idx, ts, ssrc, u.data(), u.size(), nullptr, 0, drop());
                else for (size_t o = 2; o < u.size();) { size_t c2 = std::min<size_t>(1200, u.size() - o); uint8_t h[3] = {uint8_t(u[0] & 0x81 | 49 << 1), u[1], uint8_t((o == 2) << 7 | (o + c2 == u.size()) << 6 | (u[0] >> 1 & 63))}; rtp(s, *k, 100, last && o + c2 == u.size(), idx, ts, ssrc, h, 3, &u[o], c2, drop()); o += c2; } }
        } closesocket(s); }
    void sound() { SOCKET s = udp(5900); uint32_t g = 0, idx = 0; std::unique_ptr<SrtpKeys> k; EldEncoder e; double next = now(); long at = 0; while (!stop) { next += 0.01; while (now() < next) Sleep(1); if (!stream) continue; if (g != gen) { g = gen; idx = 10; k = std::make_unique<SrtpKeys>(aOut, 0); } float p[960]; for (int i = 0; i < 480; i++, at++) p[i * 2] = p[i * 2 + 1] = float(0.02 * sin(at * 0.0576)); Bytes b = e.encode(p, false); rtp(s, *k, 101, true, idx, uint32_t(at), 0x2000 + g, b.data(), b.size(), nullptr, 0, false); } closesocket(s); }
};
static std::atomic<int> lostSeen{0};
static LRESULT CALLBACK testProc(HWND h, UINT m, WPARAM w, LPARAM l) { if (m == WM_APP + 9) lostSeen++; return DefWindowProcW(h, m, w, l); }
static void pump(double sec) { double e = now() + sec; MSG m; while (now() < e) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(5); } }

static void scenario(int W, int H, bool y444, bool deep) {
    printf("\n--- %dx%d %s at 60 fps ---\n", W, H, y444 ? "4:4:4" : "4:2:0"); Clip clip; try { clip = makeClip(W, H, 120, y444); } catch (Error&) { printf("skip  this PC's encoder would not make that test clip\n"); return; } printf("      test clip: %zu pictures\n", clip.au.size());
    HWND w = CreateWindowExW(WS_EX_NOACTIVATE, L"e2e", L"MacView test", WS_POPUP | WS_VISIBLE, 0, 0, 1280, 720, nullptr, nullptr, nullptr, nullptr);
    { FakeMac mac(clip, W, H); Renderer ren(w); AudioOut aud; std::atomic<int> pic{0}, cur{0}; std::string fail, cb; std::mutex fm; SessionConfig cfg; cfg.host = "127.0.0.2"; cfg.port = 5999; cfg.user = "tester"; cfg.password = "correct horse"; cfg.pixelW = cfg.pointW = W; cfg.pixelH = cfg.pointH = H; SessionEvents ev; std::vector<std::string> drag; uint32_t dropId = 0; std::string dropAt, name; TransferStatus copy; std::atomic<int> copies{0}; ev.macName = [&](const std::string& s) { std::lock_guard<std::mutex> l(fm); name = s; }; ev.macDrag = [&](auto& p) { std::lock_guard<std::mutex> l(fm); drag = p; }; ev.dropFolder = [&](uint32_t i, const std::string& f) { std::lock_guard<std::mutex> l(fm); dropId = i; dropAt = f; }; ev.transfer = [&](const TransferStatus& t) { if (!t.active) { std::lock_guard<std::mutex> l(fm); copy = t; copies++; } }; ev.status = [](const std::string& s) { printf("      %s\n", s.c_str()); }; ev.failed = [&](const std::string& s) { std::lock_guard<std::mutex> l(fm); fail = s; }; ev.firstPicture = [&] { pic++; }; ev.cursor = [&](const CursorShape& s) { if (s.w == 2 && s.bgra[3] == 0x80) cur++; }; ev.clipboard = [&](const std::string& s) { std::lock_guard<std::mutex> l(fm); cb = s; };
    Session s(cfg, ev, ren, aud); double t = now(); while (!pic && fail.empty() && now() - t < 12) pump(0.05); { std::lock_guard<std::mutex> l(fm); if (!fail.empty()) printf("      error: %s\n", fail.c_str()); } check(pic == 1 && mac.offers == 2, "picture arrives after two offers"); if (!pic) { DestroyWindow(w); return; }
    printf("      connected and showing in %.2f s\n", now() - t); pump(1); ren.takeStats(); s.takeStats(); pump(5); auto r = ren.takeStats(); auto m = s.takeStats(); char b[256];
    snprintf(b, 256, "smooth playback: %.1f fps, %.0f Mbit/s, receive-to-screen %.1f ms, p99 gap %.1f ms, skipped %llu, lost %llu", r.fps, m.mbps, r.latencyMs, r.gapP99Ms, r.dropped, m.lost); check(r.fps > 59 && r.fps < 61 && m.lost == 0 && r.dropped < 4 && r.gapP99Ms < 34, b); check(m.audioPackets > 480 && m.audioPackets < 520, "sound units arrive 100 a second"); check(mac.rctl > 60 && mac.acks > 200 && mac.reports > 4, "rate reports, acknowledgements and receiver reports reach the Mac");
    std::vector<uint8_t> px; int pw, ph; if (ren.snapshot(px, pw, ph)) { RECT f = Renderer::fit(W, H, pw, ph); bool ok = true; for (int i = 0; i < 4; i++) { const uint8_t* q = &px[((f.top + (f.bottom - f.top) / 4) * pw + f.left + (f.right - f.left) * (2 * i + 1) / 8) * 4]; for (int c = 0; c < 3; c++) ok &= abs(q[2 - c] - kBarsRgb[i][c]) < 12; if (!ok) { printf("      bar %d is %d,%d,%d\n", i, q[2], q[1], q[0]); break; } } check(ok, "colours on screen are right"); } else check(false, "snapshot");
    if (deep) {
        mac.jitterMs = 12; pump(1.5); ren.takeStats(); pump(4); r = ren.takeStats(); snprintf(b, 256, "12 ms of network jitter is absorbed: %.1f fps, p99 gap %.1f ms, buffer %.1f ms, skipped %llu", r.fps, r.gapP99Ms, r.bufferMs, r.dropped); check(r.fps > 58.5 && r.gapP99Ms < 34, b); mac.jitterMs = 0;
        mac.dropNext = 3; pump(1.5); check(mac.refreshes >= 1, "lost packets bring a refresh request"); ren.takeStats(); pump(1); check(ren.takeStats().fps > 55, "and the picture recovers");
        s.pointer(10, 20, 0); s.click(10, 20, 1, 2); s.click(10, 20, 0, 2); s.scroll(10, 20, 0, 60); s.key(0xffe9, true); s.key('c', true); s.key('c', false); s.key(0xffe9, false); s.sendClipboard("h\xc3\xa9llo"); mac.msg({0x14, 0, 0, 4, 0, 1, 0, 2}); Bytes sh(16, 0x11), z; sh.insert(sh.end(), 4, 0x80); z = zlibStore(sh); Bytes cu; put32(cu, 5); put32(cu, uint32_t(z.size())); put(cu, z.data(), z.size()); mac.rect(0x450, cu, 0, 0, 2, 2); mac.rect(0x450, Bytes({0, 0, 0, 5, 0, 0, 0, 0})); Bytes big; put32(big, 200000); big.resize(200004); mac.rect(16, big, 0, 0, 10, 10); pump(0.7);
        { std::lock_guard<std::mutex> l(mac.sm); int ck = 0, sc = 0, ke = 0, mv = 0; for (auto& e : mac.seen) { if (e[0] == 0x10 && e[1] == 5 && e[12] == 0xff && rd16(&e[14]) == 10 && rd16(&e[16]) == 20) ck++; if (e[0] == 0x17 && rd16(&e[6]) == 11 && rd32(&e[30]) == 60 && rd16(&e[56]) == 20) sc++; if (e[0] == 4) ke++; if (e[0] == 5) mv++; } check(ck == 2 && sc == 1 && ke == 4 && mv >= 1, "mouse, double-click, scroll and keys reach the Mac"); check(mac.clipText == "h\xc3\xa9llo", "clipboard text goes to the Mac"); }
        { std::lock_guard<std::mutex> l(fm); check(cb == "from the Mac", "clipboard text comes back"); check(fail.empty(), "session still healthy"); } check(cur == 2, "pointer shapes arrive and are recalled");
        // Files, with the video running
        wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp); std::wstring up = std::wstring(tmp) + L"macview_e2e up.bin", down = std::wstring(tmp) + L"macview_e2e down.bin"; DeleteFileW(down.c_str()); size_t n = 60 << 20; Bytes d(n); for (size_t i = 0; i < n; i++) d[i] = FakeMac::pattern(i); { FILE* f = _wfopen(up.c_str(), L"wb"); fwrite(d.data(), 1, n, f); fclose(f); }
        check(name == "Fake Mac" && s.takesFiles(), "the Mac's name and file support are read"); s.click(30, 40, 0, 0); s.offerDrag(4321, {up}); s.click(30, 40, 1, 1); for (int i = 0; i < 20; i++) { s.pointer(30 + i * 5, 40, 1); pump(0.02); } s.click(130, 40, 0, 0); pump(0.3); { std::lock_guard<std::mutex> l(fm); check(dropId == 4321 && dropAt == "/Users/tester/Desktop", "dropping files gets a folder from the Mac"); }
        ren.takeStats(); s.takeStats(); t = now(); s.files().upload(dropAt, {up}); while (!copies && now() - t < 30) pump(0.01); double took = now() - t; pump(std::max(0.0, 1 - took)); r = ren.takeStats(); snprintf(b, 256, "60 MB copied to the Mac at %.0f MB/s, video at %.1f fps, p99 gap %.1f ms, lost %llu", n / 1e6 / took, r.fps, r.gapP99Ms, s.takeStats().lost); check(!copy.failed && mac.uploads == 1 && mac.gotFile == d && mac.gotName == "macview_e2e up.bin" && r.fps > 57, b);
        s.click(300, H - 50, 1, 1); s.pointer(310, H - 50, 1); pump(0.3); { std::lock_guard<std::mutex> l(fm); check(drag.size() == 1 && macLeaf(drag[0]) == "hello.bin", "a drag of a Mac file is announced"); } s.endDrag(); s.click(310, H - 50, 0, 0);
        ren.takeStats(); s.takeStats(); t = now(); auto job = s.files().download(drag, {down}); while (!job->done && now() - t < 30) pump(0.01); took = now() - t; pump(std::max(0.0, 1 - took)); r = ren.takeStats(); Bytes e(n + 1); size_t gotN = 0; if (FILE* f = _wfopen(down.c_str(), L"rb")) { gotN = fread(e.data(), 1, n + 1, f); fclose(f); } e.resize(gotN); snprintf(b, 256, "60 MB copied from the Mac at %.0f MB/s, video at %.1f fps, p99 gap %.1f ms, lost %llu", n / 1e6 / took, r.fps, r.gapP99Ms, s.takeStats().lost); check(job->got.size() == 1 && e == d && mac.taken == 1 && r.fps > 57, b); { std::lock_guard<std::mutex> l(fm); check(fail.empty(), "session healthy after copying"); } DeleteFileW(up.c_str()); DeleteFileW(down.c_str());
        // One bad picture is recovered from; a decoder that stays broken, as after a driver fault, is reported instead of freezing the picture.
        lostSeen = 0; Decoder::testFault = true; pump(0.05); Decoder::testFault = false; pump(1.5); ren.takeStats(); pump(1); check(!lostSeen && ren.takeStats().fps > 55, "a brief decoding failure is recovered from");
        t = now(); Decoder::testFault = true; while (!lostSeen && now() - t < 10) pump(0.02); Decoder::testFault = false; snprintf(b, 256, "a decoder that stays broken is reported in %.1f s", now() - t); check(lostSeen == 1 && now() - t < 4, b); } }
    DestroyWindow(w); }
int main(int argc, char** argv) {
    WSADATA wd; WSAStartup(0x202, &wd); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); MFStartup(MF_VERSION); SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); WNDCLASSW c{}; c.lpfnWndProc = testProc; c.lpszClassName = L"e2e"; RegisterClassW(&c);
    if (argc > 1) { try { Clip k = makeClip(1920, 1080, 120, true); for (double end = now() + atof(argv[1]); now() < end;) { // one viewer after another
        FakeMac mac(k, 1920, 1080); printf("serving\n"); fflush(stdout); while (now() < end && !mac.left) pump(0.05); int keys = 0, clicks = 0; for (auto& e : mac.seen) { keys += e[0] == 4; clicks += e[0] == 0x10; } printf("input seen: %zu, keys %d, clicks %d\n", mac.seen.size(), keys, clicks); std::lock_guard<std::mutex> l(mac.sm); printf("clipboard received: [%s]\n", mac.clipText.c_str()); fflush(stdout); } } catch (std::exception& e) { check(false, e.what()); } return fails; }
    try { scenario(2560, 1440, false, true); scenario(3840, 2160, true, false); scenario(2560, 1440, true, false);
        printf("\n--- wrong password ---\n"); Clip none; HWND w = CreateWindowExW(0, L"e2e", L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr); { FakeMac mac(none, 1, 1); Renderer r(w); AudioOut a; std::atomic<bool> done{false}; std::string why; SessionConfig cfg; cfg.host = "127.0.0.2"; cfg.port = 5999; cfg.user = "tester"; cfg.password = "nope"; SessionEvents ev; ev.status = [](auto&) {}; ev.failed = [&](const std::string& s) { why = s; done = true; }; Session s(cfg, ev, r, a); for (int i = 0; i < 100 && !done; i++) pump(0.05); check(done && why.find("did not accept") != std::string::npos, "a wrong password is explained"); }
    } catch (std::exception& e) { check(false, e.what()); }
    printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails); return fails; }
