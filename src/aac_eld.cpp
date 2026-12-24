#include "aac_eld.h"
#include "aac_tables.h"
#include <cmath>
#include <memory>
#include <algorithm>

namespace {
constexpr int N = 960; // the transform length for 480-sample frames
constexpr double PI = 3.14159265358979323846;

struct Corrupt {};
struct BitReader {
    const uint8_t* p; size_t bits, at = 0;
    uint32_t peek(int n) const {
        uint32_t v = 0;
        for (int i = 0; i < n; i++) { size_t b = at + i; v = v << 1 | (b < bits ? p[b >> 3] >> (7 - (b & 7)) & 1 : 0); }
        return v;
    }
    uint32_t get(int n) { uint32_t v = peek(n); at += n; if (at > bits) throw Corrupt{}; return v; }
};

// Canonical-by-length lookup: up to 16 bits for the spectrum, 19 for scalefactors.
struct Vlc {
    int maxBits = 0; std::vector<uint32_t> tab;
    template <class C> void build(const C* code, const uint8_t* bits, int n) {
        for (int i = 0; i < n; i++) maxBits = std::max<int>(maxBits, bits[i]);
        tab.assign(size_t(1) << maxBits, 0);
        for (int i = 0; i < n; i++) {
            size_t first = size_t(code[i]) << (maxBits - bits[i]), cnt = size_t(1) << (maxBits - bits[i]);
            for (size_t k = 0; k < cnt; k++) tab[first + k] = uint32_t(i) << 8 | bits[i];
        }
    }
    int get(BitReader& b) const {
        uint32_t e = tab[b.peek(maxBits)];
        if (!e) throw Corrupt{};
        b.get(e & 255);
        return int(e >> 8);
    }
};
struct Tables {
    Vlc sf, cb[12];
    std::unique_ptr<float[]> cosine{new float[N * 480]};
    float pow43[8192];
    Tables() {
        sf.build(kSfCode, kSfBits, 121);
        cb[1].build(kCode1, kBits1, 81); cb[2].build(kCode2, kBits2, 81); cb[3].build(kCode3, kBits3, 81);
        cb[4].build(kCode4, kBits4, 81); cb[5].build(kCode5, kBits5, 81); cb[6].build(kCode6, kBits6, 81);
        cb[7].build(kCode7, kBits7, 64); cb[8].build(kCode8, kBits8, 64); cb[9].build(kCode9, kBits9, 169);
        cb[10].build(kCode10, kBits10, 169); cb[11].build(kCode11, kBits11, 289);
        // x[n] = -2/N * sum spec[k] cos(2pi/N (n + n0)(k + 1/2)), n0 = (1 - N/2) / 2
        for (int n = 0; n < N; n++)
            for (int k = 0; k < 480; k++)
                cosine[n * 480 + k] = float(-2.0 / N * cos(2 * PI / N * (n + (1 - N / 2) / 2.0) * (k + 0.5)));
        for (int i = 0; i < 8192; i++) pow43[i] = float(pow(i, 4.0 / 3));
    }
};
const Tables& T() { static const Tables t; return t; }

struct Tns { int filters = 0, length[4], order[4]; bool down[4]; float lpc[4][33]; };
struct Channel {
    int globalGain = 0, cb[36] = {}; float scale[36] = {};
    Tns tns; float spec[480] = {};
};

void readTns(BitReader& b, Tns& t) {
    t.filters = b.get(2);
    if (!t.filters) return;
    int res = b.get(1) + 3;
    for (int f = 0; f < t.filters; f++) {
        t.length[f] = b.get(6);
        t.order[f] = b.get(5);
        if (t.order[f] > 20) throw Corrupt{};
        if (!t.order[f]) continue;
        t.down[f] = b.get(1);
        int compress = b.get(1), bits = res - compress;
        float* a = t.lpc[f];
        a[0] = 1;
        for (int m = 1; m <= t.order[f]; m++) {
            int c = int(b.get(bits));
            if (c >= 1 << (bits - 1)) c -= 1 << bits;
            double q = c >= 0 ? ((1 << (res - 1)) - 0.5) / (PI / 2) : ((1 << (res - 1)) + 0.5) / (PI / 2);
            float k = float(sin(c / q)), tmp[33];
            for (int i = 1; i < m; i++) tmp[i] = a[i] + k * a[m - i];
            for (int i = 1; i < m; i++) a[i] = tmp[i];
            a[m] = k;
        }
    }
}
void applyTns(const Tns& t, float* spec, int maxSfb) {
    int bottom = 35;
    for (int f = 0; f < t.filters; f++) {
        int top = bottom;
        bottom = std::max(0, top - t.length[f]);
        if (!t.order[f]) continue;
        int start = kSwb480[std::min({bottom, 31, maxSfb})], end = kSwb480[std::min({top, 31, maxSfb})];
        int step = t.down[f] ? -1 : 1, at = t.down[f] ? end - 1 : start;
        for (int i = 0; i < end - start; i++, at += step)
            for (int m = 1; m <= std::min(i, t.order[f]); m++) spec[at] -= spec[at - m * step] * t.lpc[f][m];
    }
}

void readChannel(BitReader& b, Channel& c, int maxSfb, uint32_t& seed) {
    c.globalGain = b.get(8);
    for (int s = 0; s < maxSfb;) { // section data
        int cb = b.get(4), len = 0, inc;
        if (cb == 12) throw Corrupt{};
        do { inc = b.get(5); len += inc; } while (inc == 31);
        if (s + len > maxSfb) throw Corrupt{};
        while (len--) c.cb[s++] = cb;
    }
    int sf = c.globalGain, is = 0, noise = c.globalGain - 90; bool firstNoise = true;
    for (int s = 0; s < maxSfb; s++) {
        int cb = c.cb[s];
        if (!cb) continue;
        if (cb >= 14) { is += T().sf.get(b) - 60; c.scale[s] = powf(0.5f, 0.25f * is); }
        else if (cb == 13) {
            if (firstNoise) { noise += int(b.get(9)) - 256; firstNoise = false; } else noise += T().sf.get(b) - 60;
            c.scale[s] = powf(2.f, 0.25f * noise);
        } else {
            sf += T().sf.get(b) - 60;
            if (sf < 0 || sf > 255) throw Corrupt{};
            c.scale[s] = powf(2.f, 0.25f * (sf - 100));
        }
    }
    if (b.get(1)) readTns(b, c.tns);
    for (int s = 0; s < maxSfb; s++) {
        int cb = c.cb[s], from = kSwb480[s], to = kSwb480[s + 1];
        if (!cb || cb >= 14) continue;
        if (cb == 13) {
            float energy = 0;
            for (int i = from; i < to; i++) { seed = seed * 1664525u + 1013904223u; c.spec[i] = float(int32_t(seed)); energy += c.spec[i] * c.spec[i]; }
            float g = c.scale[s] / sqrtf(std::max(energy, 1e-9f));
            for (int i = from; i < to; i++) c.spec[i] *= g;
            continue;
        }
        const int dim = cb < 5 ? 4 : 2;
        const bool isSigned = cb <= 2 || cb == 5 || cb == 6;
        const int base = cb < 5 ? 3 : cb < 7 ? 9 : cb < 9 ? 8 : cb < 11 ? 13 : 17;
        for (int i = from; i < to; i += dim) {
            int idx = T().cb[cb].get(b), v[4];
            for (int d = dim; d--;) { v[d] = idx % base; idx /= base; }
            if (isSigned) for (int d = 0; d < dim; d++) v[d] -= base / 2;
            else for (int d = 0; d < dim; d++) if (v[d] && b.get(1)) v[d] = -v[d];
            for (int d = 0; d < dim; d++) {
                int m = abs(v[d]);
                if (cb == 11 && m == 16) {
                    int n = 4;
                    while (b.get(1)) if (++n > 12) throw Corrupt{};
                    m = (1 << n) + b.get(n);
                }
                c.spec[i + d] = (v[d] < 0 ? -1.f : 1.f) * T().pow43[m] * c.scale[s];
            }
        }
    }
}
} // namespace

AacEld::AacEld() { T(); }
void AacEld::reset() { memset(overlap_, 0, sizeof overlap_); }

void AacEld::synth(int ch, const float* spec, float* out, int stride) {
    const float* C = T().cosine.get();
    float x[N];
    int top = 480;
    while (top && spec[top - 1] == 0) top--;
    for (int n = 0; n < N; n++) {
        const float* row = C + n * 480;
        float s = 0; // written so the compiler can vectorise it under /fp:fast
        for (int k = 0; k < top; k++) s += row[k] * spec[k];
        x[n] = s;
    }
    // The transform has period 2N with x[n+N] = -x[n]; the window spans 2N, and its first 120 points are zero.
    float* ov = overlap_[ch];
    float z[2 * N];
    for (int n = 0; n < 2 * N; n++) z[n] = n < 120 ? 0 : (n < N ? x[n] : -x[n - N]) * kEldWindow480[n - 120];
    for (int n = 0; n < 480; n++) out[n * stride] = ov[n] + z[n];
    for (int n = 0; n < 960; n++) ov[n] = ov[n + 480] + z[n + 480];
    for (int n = 960; n < 1440; n++) ov[n] = z[n + 480];
}

bool AacEld::decode(const uint8_t* p, size_t n, float* out) {
    Channel c[2];
    bool ok = true;
    int maxSfb = 0;
    try {
        BitReader b{p, n * 8};
        maxSfb = b.get(6);
        if (maxSfb > 35) throw Corrupt{};
        int ms = b.get(2); bool mask[36] = {};
        if (ms == 3) throw Corrupt{};
        for (int s = 0; s < maxSfb; s++) mask[s] = ms == 2 || (ms == 1 && b.get(1));
        readChannel(b, c[0], maxSfb, noise_);
        readChannel(b, c[1], maxSfb, noise_);
        for (int s = 0; s < maxSfb; s++) {
            int from = kSwb480[s], to = kSwb480[s + 1], r = c[1].cb[s];
            if (r >= 14) {
                float g = (r == 15 ? 1.f : -1.f) * (ms == 1 && mask[s] ? -1.f : 1.f) * c[1].scale[s];
                for (int i = from; i < to; i++) c[1].spec[i] = c[0].spec[i] * g;
            } else if (mask[s] && r != 13 && c[0].cb[s] != 13) {
                for (int i = from; i < to; i++) { float l = c[0].spec[i], q = c[1].spec[i]; c[0].spec[i] = l + q; c[1].spec[i] = l - q; }
            }
        }
        for (auto& ch : c) applyTns(ch.tns, ch.spec, maxSfb);
    } catch (Corrupt&) {
        ok = false;
        memset(c[0].spec, 0, sizeof c[0].spec); memset(c[1].spec, 0, sizeof c[1].spec);
    }
    for (int ch = 0; ch < 2; ch++) synth(ch, c[ch].spec, out + ch, 2);
    for (int i = 0; i < 960; i++) out[i] = std::clamp(out[i] / 32768.f, -1.f, 1.f);
    return ok;
}
