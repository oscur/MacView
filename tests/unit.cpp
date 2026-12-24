#include "eld_enc.h"
#include "../src/media_proto.h"
#include "../src/zlib_lite.h"
#include "../src/files.h"
#include <map>
#include "vectors.h"
static int fails = 0;
static void check(bool ok, const char* what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }
static Bytes hex(const char* s) { Bytes b; for (; *s; s += 2) { unsigned v; sscanf(s, "%2x", &v); b.push_back(uint8_t(v)); } return b; }
// The Mac's end of the file messages, without a network.
struct FileMac {
    std::vector<Bytes> sent; std::mutex m; std::function<void(const Bytes&)> on; TransferStatus last; std::atomic<int> ends{0};
    FileTransfers t{[this](Bytes b) { { std::lock_guard<std::mutex> l(m); sent.push_back(b); } if (on) on(b); return true; }, [this](const TransferStatus& s) { if (!s.active) { std::lock_guard<std::mutex> l(m); last = s; ends++; } }};
    static Bytes reply(uint32_t id, int cmd, Bytes f) { Bytes b; put16(b, 1); put16(b, cmd); put32(b, id); put(b, f.data(), f.size()); return b; }
    void play(uint32_t id, const Bytes& stream) { for (size_t at = 0; at + 6 <= stream.size();) { size_t n = rd32(&stream[at + 2]); Bytes b(stream.begin() + at + 6, stream.begin() + at + 6 + n); wr32(&b[4], id); t.receive(b); at += 6 + n; } }
    std::shared_ptr<DownloadJob> fetch(const Bytes& stream, const std::wstring& to) { on = [this, stream](const Bytes& b) { if (rd16(&b[8]) == 1) play(rd32(&b[10]), stream); }; int was = ends; auto j = t.download({"/Users/x/thing"}, {to}); for (int i = 0; i < 500 && ends == was; i++) Sleep(10); on = nullptr; return j; }
};
static std::map<std::wstring, std::pair<Bytes, uint64_t>> tree(const std::wstring& dir, const std::wstring& at = L"") {
    std::map<std::wstring, std::pair<Bytes, uint64_t>> out; WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW((dir + at + L"\\*").c_str(), &f); if (h == INVALID_HANDLE_VALUE) return out;
    do { std::wstring n = f.cFileName; if (n == L"." || n == L"..") continue; std::wstring p = at + L"\\" + n; Bytes d; uint64_t when = (uint64_t(f.ftLastWriteTime.dwHighDateTime) << 32 | f.ftLastWriteTime.dwLowDateTime) / 1000000;
        if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { d = {'d', 'i', 'r'}; out.merge(tree(dir, p)); } else { d.resize(f.nFileSizeLow); FILE* i = _wfopen((dir + p).c_str(), L"rb"); if (i) { fread(d.data(), 1, d.size(), i); fclose(i); } }
        out[p] = {d, when}; } while (FindNextFileW(h, &f)); FindClose(h); return out;
}
static void writeFile(const std::wstring& p, const Bytes& b) { FILE* f = _wfopen(p.c_str(), L"wb"); fwrite(b.data(), 1, b.size(), f); fclose(f); }
static uint64_t rd64be(const uint8_t* p) { return uint64_t(rd32(p)) << 32 | rd32(p + 4); }
static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static void files() {
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp); std::wstring dir = std::wstring(tmp) + L"macview_unit_" + std::to_wstring(GetCurrentProcessId()); CreateDirectoryW(dir.c_str(), nullptr); FileMac mac;
    auto j = mac.fetch(hex(kMacFile), dir + L"\\one.txt"); auto t = tree(dir); auto& one = t[L"\\one.txt"];
    check(j->done && j->got.size() == 1 && std::string(one.first.begin(), one.first.end()) == "hello from the Mac\n" && !mac.last.failed, "files: a real Mac's file is received");
    check(one.second * 1000000 / 10000000 - 9561628800ull == 0xe729bbf5ull, "files: it keeps the Mac's date");
    j = mac.fetch(hex(kMacFolder), dir + L"\\linkdir"); t = tree(dir + L"\\linkdir"); check(j->got.size() == 1 && t.size() == 2 && t[L"\\target.txt"].first.size() == 5 && t.count(L"\\sub") && mac.last.text.find(L"3 links were left out") != std::wstring::npos, "files: a real Mac's folder is received, its links left out");
    // Out and back: what we send must be what we can read, and the captures above prove the reading.
    std::wstring src = dir + L"\\M\u00fcsic \u65e5\u672c"; CreateDirectoryW(src.c_str(), nullptr); CreateDirectoryW((src + L"\\a").c_str(), nullptr); CreateDirectoryW((src + L"\\a\\deep").c_str(), nullptr); CreateDirectoryW((src + L"\\z empty").c_str(), nullptr);
    Bytes big; uint32_t r = 7; for (int i = 0; i < 200001; i++) { r = r * 1664525 + 1013904223; big.push_back(uint8_t(r >> 20)); }
    writeFile(src + L"\\a\\big.bin", big); writeFile(src + L"\\a\\deep\\x", {1}); writeFile(src + L"\\nothing", {}); writeFile(src + L"\\b.txt", {'h', 'i'}); Bytes exact(65536, 9); writeFile(src + L"\\c", exact);
    mac.sent.clear(); mac.on = [&](const Bytes& b) { if (rd16(&b[8]) == 104) mac.t.receive(FileMac::reply(rd32(&b[10]), 200, {0, 0, 0, 1, 'M', 0})); }; int was = mac.ends; mac.t.upload("/Users/x/Desktop", {src}); for (int i = 0; i < 500 && mac.ends == was; i++) Sleep(10); mac.on = nullptr;
    Bytes stream; bool shape = mac.sent.size() > 5 && rd16(&mac.sent[0][8]) == 2 && std::string(mac.sent[0].begin() + 24, mac.sent[0].end() - 1) == "/Users/x/Desktop" && rd64be(&mac.sent[1][22]) == 200001 + 1 + 2 + 65536 && rd64be(&mac.sent[1][38]) == 5 && rd64be(&mac.sent[1][54]) == 4;
    for (size_t i = 1; i < mac.sent.size(); i++) if (rd16(&mac.sent[i][8]) >= 100) put(stream, mac.sent[i].data(), mac.sent[i].size());
    check(shape && !mac.last.failed && mac.last.text.find(L"to Desktop on the Mac") != std::wstring::npos, "files: a folder is sent, with its totals");
    mac.fetch(stream, dir + L"\\back"); { auto x = tree(src), y = tree(dir + L"\\back"); bool same = x.size() == 8 && y.size() == 8; for (auto& [k, v] : x) { auto& w = y[k]; bool data = v.first == w.first; long long off = (long long)v.second - (long long)w.second; if (!data || llabs(off) > 1) { same = false; printf("      %ls: %zu/%zu bytes, date off by %lld00 ms\n", k.c_str(), v.first.size(), w.first.size(), off); } }
    check(same, "files: contents, names and dates survive the round trip"); }
    auto item = [](int kind, int depth, const char* name, uint64_t size) { Bytes f = {uint8_t(kind)}; f.resize(42); put64(f, size); f.resize(90); put16(f, 0); put16(f, depth); put16(f, 0x81a4); put32(f, 0x7e); put16(f, uint32_t(strlen(name))); put16(f, 0); put(f, name, strlen(name) + 1); Bytes b = {0x22, 0}; put32(b, uint32_t(f.size() + 8)); put(b, FileMac::reply(0, 101, f).data(), f.size() + 8); return b; };
    auto wrap = [](int cmd, Bytes f) { Bytes b = {0x22, 0}; put32(b, uint32_t(f.size() + 8)); Bytes m = FileMac::reply(0, cmd, f); put(b, m.data(), m.size()); return b; };
    auto cat = [](std::initializer_list<Bytes> l) { Bytes o; for (auto& b : l) put(o, b.data(), b.size()); return o; }; Bytes end = wrap(104, {0, 0, 0, 0});
    mac.fetch(cat({item(2, 0, "top", 0), item(1, 1, "../../evil", 0), item(1, 1, "..", 0), item(1, 1, "CON.txt", 0), item(1, 1, "a:b", 0), item(1, 1, "a/b", 0), item(1, 1, "READ", 0), item(1, 1, "read", 0), end}), dir + L"\\safe"); t = tree(dir + L"\\safe");
    check(t.size() == 7 && t.count(L"\\.._.._evil") && t.count(L"\\_") && t.count(L"\\_CON.txt") && t.count(L"\\a_b") && t.count(L"\\a_b 2") && t.count(L"\\read 2") && !exists(dir + L"\\evil"), "files: names cannot leave the folder or clash");
    auto bad = [&](const Bytes& s) { auto k = mac.fetch(s, dir + L"\\bad"); return k->done && k->got.empty() && mac.last.failed && !exists(dir + L"\\bad"); };
    check(bad(cat({item(2, 0, "t", 0), item(1, 2, "x", 0), end})) && bad(cat({item(1, 0, "t", 1), wrap(102, {0, 0, 0, 2, 1, 2}), end})) && bad(cat({item(1, 0, "t", 5), wrap(102, {0, 0, 0, 2, 1, 2}), end})) && bad(cat({item(1, 0, "t", 5), wrap(102, {0, 0, 9, 2, 1, 2}), end})) && bad(wrap(101, {1})), "files: broken transfers fail and leave nothing");
    check(bad(wrap(104, {0xd5, 0xff, 0xff, 0xff})) && mac.last.text.find(L"no longer there") != std::wstring::npos, "files: a missing file is explained");
    { Bytes a(3000, 'q'), za = zlibPack(a), f1; put16(f1, 1); put32(f1, 3000); put32(f1, uint32_t(za.size())); put(f1, za.data(), za.size()); // the second piece leans on the first: a match 3000 back
      Bytes f2; put16(f2, 1); put32(f2, 4); Bytes zb = {0x00, 0x04, 0x00, 0xfb, 0xff, 'w', 'x', 'y', 'z', 0, 0, 0, 0xff, 0xff}; put32(f2, uint32_t(zb.size())); put(f2, zb.data(), zb.size());
      mac.fetch(cat({item(1, 0, "t", 3004), wrap(103, f1), wrap(103, f2), end}), dir + L"\\packed"); t = tree(dir); auto& p = t[L"\\packed"].first; check(p.size() == 3004 && p[2999] == 'q' && p[3003] == 'z', "files: compressed pieces are unpacked"); }
    { mac.sent.clear(); mac.on = [&](const Bytes& b) { if (rd16(&b[8]) == 1) { uint32_t id = rd32(&b[10]); mac.play(id, cat({item(1, 0, "t", 100), wrap(102, {0, 0, 0, 1, 1})})); } }; was = mac.ends; auto k = mac.t.download({"/x/t", "/x/u"}, {dir + L"\\t", dir + L"\\u"}); Sleep(200); bool half = exists(dir + L"\\t"); mac.t.cancel(); for (int i = 0; i < 300 && mac.ends == was; i++) Sleep(10); mac.on = nullptr;
      check(half && k->done && k->got.empty() && !exists(dir + L"\\t") && rd16(&mac.sent.back()[8]) == 5 && mac.last.text == L"Copy stopped.", "files: cancelling tells the Mac and removes the half file"); }
    { mac.on = [&](const Bytes& b) { if (rd16(&b[8]) == 2) mac.t.receive(FileMac::reply(rd32(&b[10]), 200, {0, 5, 0, 0, 0})); }; was = mac.ends; mac.t.upload("/System", {src + L"\\c"}); for (int i = 0; i < 300 && mac.ends == was; i++) Sleep(10); mac.on = nullptr; check(mac.last.failed && mac.last.text.find(L"does not allow writing") != std::wstring::npos, "files: a refused folder is explained"); }
    { Bytes o = dragOffer(77, {src, src + L"\\b.txt"}); auto p = dragPaths(zlibInflate(&o[16], o.size() - 16, 1 << 20)); check(rd32(&o[4]) == 77 && o.size() == 16 + rd32(&o[12]) && !memcmp(&o[o.size() - 4], "\0\0\xff\xff", 4) && p.size() == 2 && widen(macLeaf(p[0])) == L"M\u00fcsic \u65e5\u672c" && p[1] == "/private/tmp/b.txt", "files: a drag names its files"); }
    removeTree(dir); check(!exists(dir), "files: test folder removed");
}
int main() {
    check(modExp(hex(kBase), hex(kExp), hex(kMod)) == hex(kPow), "4096-bit modular power matches Python");
    double t = now(); modExp(hex(kBase), hex(kExp), hex(kMod)); printf("      (%.0f ms)\n", (now() - t) * 1000);
    Bytes z = hex(kZ), plain = hex(kPlain), stored = zlibStore(plain);
    check(zlibInflate(z.data(), z.size(), 1 << 20) == plain, "inflate: dynamic Huffman from zlib");
    Bytes zf = hex(kZfixed); check(zlibInflate(zf.data(), zf.size(), 1 << 20) == plain, "inflate: fixed Huffman, sync flush, no end block");
    check(zlibInflate(stored.data(), stored.size(), 1 << 20) == plain, "stored zlib round trip");
    { // the compressor used for the clipboard
        uint32_t r = 1; auto rnd = [&] { r = r * 1664525 + 1013904223; return r >> 16; }; bool ok = true;
        for (int n : {0, 1, 2, 3, 4, 100, 258, 259, 5000, 70000}) for (int kind = 0; kind < 3; kind++) {
            Bytes d; for (int i = 0; i < n; i++) d.push_back(uint8_t(kind == 0 ? 0 : kind == 1 ? rnd() : i > 40000 ? d[i - 40000 + rnd() % 2] : "abcde"[rnd() % 5]));
            Bytes p = zlibPack(d); ok &= zlibInflate(p.data(), p.size(), 1 << 20) == d;
        }
        check(ok, "packed zlib round trips");
    }
    bool threw = false; try { zlibInflate(z.data(), z.size(), 100); } catch (Error&) { threw = true; } check(threw, "inflate refuses oversized output");
    { // RFC 6188, 7.2
        MasterKey k; Bytes m = hex("f0f04914b513f2763a1b1fa130f10e2998f6f6e43e4309d1e622a0e332b9f1b63b04803de51ee7c96423ab5b78d2"); memcpy(k.data(), m.data(), 46);
        SrtpKeys s(k, 0);
        check(s.cipherKey == hex("5ba1064e30ec51613cad926c5a28ef731ec7fb397f70a960653caf06554cd8c4"), "SRTP cipher key (RFC 6188)");
        check(s.authKey == hex("fd9c32d39ed5fbb5a9dc96b30818454d1313dc05"), "SRTP auth key (RFC 6188)");
        check(Bytes(s.salt, s.salt + 14) == hex("fa31791685ca444a9e07c6c64e93"), "SRTP salt (RFC 6188)");
    }
    for (int ms = 0; ms < 3; ms++) { // 0: transform alone, 1: L/R bitstream, 2: M/S bitstream
        EldEncoder enc; AacEld dec; std::vector<float> in, out; double worst = 0;
        for (int f = 0; f < 60; f++) {
            float pcm[960], o[960]; for (int i = 0; i < 480; i++) { double at = f * 480 + i; pcm[i * 2] = float(0.4 * sin(at * 0.0576) + 0.2 * sin(at * 0.71)); pcm[i * 2 + 1] = float(0.5 * sin(at * 0.131)); }
            in.insert(in.end(), pcm, pcm + 960); double a;
            if (!ms) { float X[480]; a = now(); for (int c = 0; c < 2; c++) { enc.spectrum(pcm, c, X); dec.synth(c, X, o + c, 2); } for (float& v : o) v /= 32768; }
            else { Bytes b = enc.encode(pcm, ms == 2); a = now(); if (!dec.decode(b.data(), b.size(), o)) { check(false, "AAC-ELD unit decodes"); break; } if (f > 5) worst = std::max(worst, now() - a); }
            out.insert(out.end(), o, o + 960);
        }
        double best = -99; int lag = 0;
        for (int d = 0; d < 1920; d++) { double s = 0, e = 0; for (int i = 960 * 10; i < 960 * 50; i += 1) { double x = in[i], y = out[i + d * 2]; s += x * x; e += (x - y) * (x - y); } double snr = 10 * log10(s / (e + 1e-12)); if (snr > best) { best = snr; lag = d; } }
        char msg[128]; snprintf(msg, 128, "AAC-ELD %s: %.1f dB, %d samples delay, slowest unit %.2f ms", ms == 0 ? "transform" : ms == 1 ? "left/right" : "mid/side", best, lag, worst * 1000); check(best > (ms ? 40 : 60), msg);
    }
    { AacEld d; float o[960]; bool ok = true; uint8_t junk[400]; for (int i = 0; i < 20000; i++) { randomBytes(junk, 400); d.decode(junk, 1 + i % 400, o); for (float v : o) ok &= v >= -1 && v <= 1; } check(ok, "20000 corrupt sound units stay in range"); }
    {   // Depacketizer: loss drops pictures until a refresh or key picture
        Depacketizer d; Picture p; uint8_t idr[] = {19 << 1, 1, 9, 9}, trail[] = {1 << 1, 1, 7, 7}; uint8_t fs[] = {49 << 1, 1, 0x80 | 1, 5}, fe[] = {49 << 1, 1, 0x40 | 1, 6}; uint16_t q = 65533;
        auto push = [&](uint8_t* b, size_t n, uint32_t ts, bool m, bool r = false) { RtpPacket k{100, m, r, q++, ts, 1, b, n}; return d.push(k, 0, p); };
        check(!push(trail, 4, 1, true) && push(idr, 4, 2, true) && p.key && push(trail, 4, 3, true), "pictures start at a keyframe");
        check(!push(fs, 4, 4, false) && push(fe, 4, 4, true) && p.data == Bytes({0, 0, 0, 1, 2, 1, 5, 6}), "fragments join");
        q++; check(!push(trail, 4, 6, true) && d.waiting() && !push(trail, 4, 7, true) && d.lost == 1, "a lost packet holds the picture");
        check(push(trail, 4, 8, true, true) && push(trail, 4, 9, true) && !d.waiting(), "a refresh picture resumes");
        push(fs, 4, 10, false); check(!push(trail, 4, 11, true) || d.waiting(), "a picture without its end is dropped");
    }
    files();
    printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails); return fails;
}
