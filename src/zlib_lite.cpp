#include "zlib_lite.h"
#include <algorithm>

namespace {
struct End {};
struct Bits {
    const uint8_t* p; const uint8_t* end; uint32_t buf = 0; int n = 0;
    uint32_t get(int c) {
        while (n < c) { if (p == end) throw End{}; buf |= uint32_t(*p++) << n; n += 8; }
        uint32_t v = buf & ((1u << c) - 1); buf >>= c; n -= c; return v;
    }
};
struct Huff {
    uint16_t count[16] = {}, sym[320] = {};
    void build(const uint8_t* len, int n) {
        memset(count, 0, sizeof count);
        for (int i = 0; i < n; i++) count[len[i]]++;
        count[0] = 0;
        uint16_t off[16] = {};
        for (int i = 1; i < 15; i++) off[i + 1] = off[i] + count[i];
        for (int i = 0; i < n; i++) if (len[i]) sym[off[len[i]]++] = uint16_t(i);
    }
    int decode(Bits& b) const {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= b.get(1);
            int c = count[l];
            if (code - first < c) return sym[index + code - first];
            index += c; first = (first + c) << 1; code <<= 1;
        }
        throw Error("corrupt compressed data");
    }
};
}

static void inflate(const uint8_t* p, size_t n, size_t limit, Bytes& out) { // raw deflate, added to `out`, which may start with history
    static const uint16_t lb[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t le[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t db[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t de[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    Bits b{p, p + n};
    auto room = [&](size_t k) { if (out.size() + k > limit) throw Error("compressed data is larger than expected"); };
    try {
        for (bool last = false; !last;) {
            last = b.get(1);
            uint32_t type = b.get(2);
            if (type == 0) {
                b.get(b.n & 7);
                uint32_t len = b.get(16), inv = b.get(16);
                if ((len ^ inv) != 0xffff) throw Error("corrupt compressed data");
                room(len);
                while (b.n && len) { out.push_back(uint8_t(b.get(8))); len--; }
                if (size_t(b.end - b.p) < len) throw End{};
                out.insert(out.end(), b.p, b.p + len); b.p += len;
                continue;
            }
            if (type == 3) throw Error("corrupt compressed data");
            uint8_t len[320] = {};
            Huff lit, dist;
            if (type == 1) {
                for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                lit.build(len, 288);
                memset(len, 5, 30); dist.build(len, 30);
            } else {
                static const uint8_t order[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
                int nl = b.get(5) + 257, nd = b.get(5) + 1, nc = b.get(4) + 4;
                for (int i = 0; i < nc; i++) len[order[i]] = uint8_t(b.get(3));
                Huff cl; cl.build(len, 19);
                memset(len, 0, sizeof len);
                for (int i = 0; i < nl + nd;) {
                    int s = cl.decode(b);
                    if (s < 16) { len[i++] = uint8_t(s); continue; }
                    uint8_t v = 0; int rep;
                    if (s == 16) { if (!i) throw Error("corrupt compressed data"); v = len[i - 1]; rep = 3 + b.get(2); }
                    else rep = s == 17 ? 3 + b.get(3) : 11 + b.get(7);
                    if (i + rep > nl + nd) throw Error("corrupt compressed data");
                    while (rep--) len[i++] = v;
                }
                lit.build(len, nl); dist.build(len + nl, nd);
            }
            for (;;) {
                int s = lit.decode(b);
                if (s < 256) { room(1); out.push_back(uint8_t(s)); continue; }
                if (s == 256) break;
                if (s > 285) throw Error("corrupt compressed data");
                size_t l = lb[s - 257] + b.get(le[s - 257]);
                int d = dist.decode(b);
                if (d > 29) throw Error("corrupt compressed data");
                size_t back = db[d] + b.get(de[d]);
                if (back > out.size()) throw Error("corrupt compressed data");
                room(l);
                for (size_t from = out.size() - back; l--; from++) { uint8_t v = out[from]; out.push_back(v); }
            }
        }
    } catch (End&) {} // a sync-flushed stream simply stops
}
static void header(const uint8_t* p, size_t n) { if (n < 2 || (p[0] & 15) != 8 || rd16(p) % 31) throw Error("not a zlib stream"); }
Bytes zlibInflate(const uint8_t* p, size_t n, size_t limit) { header(p, n); Bytes out; inflate(p + 2, n - 2, limit, out); return out; }
Bytes zlibInflateNext(const uint8_t* p, size_t n, size_t limit, Bytes& window, bool first) {
    if (first) { header(p, n); p += 2; n -= 2; window.clear(); }
    size_t had = window.size(); inflate(p, n, had + limit, window);
    Bytes out(window.begin() + had, window.end());
    if (window.size() > 32768) window.erase(window.begin(), window.end() - 32768);
    return out;
}

Bytes zlibStore(const Bytes& d) {
    Bytes out = {0x78, 0x01};
    size_t at = 0;
    do {
        size_t n = std::min<size_t>(65535, d.size() - at);
        bool last = at + n == d.size();
        put8(out, last);
        put8(out, uint32_t(n)); put8(out, uint32_t(n >> 8)); put8(out, uint32_t(~n)); put8(out, uint32_t(~n >> 8));
        out.insert(out.end(), d.begin() + at, d.begin() + at + n);
        at += n;
    } while (at < d.size());
    uint32_t a = 1, b = 0;
    for (uint8_t c : d) { a = (a + c) % 65521; b = (b + a) % 65521; }
    put32(out, b << 16 | a);
    return out;
}

Bytes zlibPack(const Bytes& d) {
    static const int lenBase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const int lenBits[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const int distBase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const int distBits[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    Bytes out = {0x78, 0x9c};
    uint32_t acc = 0; int have = 0;
    auto bits = [&](uint32_t v, int n) { acc |= v << have; have += n; while (have >= 8) { out.push_back(uint8_t(acc)); acc >>= 8; have -= 8; } };
    auto code = [&](uint32_t v, int n) { uint32_t r = 0; for (int i = 0; i < n; i++) r |= (v >> i & 1) << (n - 1 - i); bits(r, n); }; // Huffman codes go in top bit first
    auto symbol = [&](int s) {
        if (s < 144) code(0x30 + s, 8); else if (s < 256) code(0x190 + s - 144, 9); else if (s < 280) code(s - 256, 7); else code(0xc0 + s - 280, 8);
    };
    bits(0, 1); bits(1, 2); // fixed codes, and not marked as the last block
    std::vector<int64_t> head(1 << 15, -1);
    auto hash = [&](size_t i) { return ((d[i] << 16 | d[i + 1] << 8 | d[i + 2]) * 2654435761u) >> 17; };
    for (size_t i = 0; i < d.size();) {
        size_t len = 0, dist = 0;
        if (i + 3 <= d.size()) {
            auto& h = head[hash(i)];
            if (h >= 0 && i - size_t(h) <= 32768) {
                size_t max = std::min<size_t>(258, d.size() - i), from = size_t(h);
                while (len < max && d[from + len] == d[i + len]) len++;
                dist = i - from;
            }
            h = int64_t(i);
        }
        if (len < 3) { symbol(d[i++]); continue; }
        int l = 28; while (lenBase[l] > int(len)) l--;
        int k = 29; while (distBase[k] > int(dist)) k--;
        symbol(257 + l); bits(uint32_t(len - lenBase[l]), lenBits[l]);
        code(k, 5); bits(uint32_t(dist - distBase[k]), distBits[k]);
        for (size_t e = i + len; ++i < e;) if (i + 3 <= d.size()) head[hash(i)] = int64_t(i);
    }
    symbol(256); bits(0, 3); if (have) bits(0, 8 - have); // then an empty stored block: a sync flush
    out.insert(out.end(), {0, 0, 0xff, 0xff});
    return out;
}
