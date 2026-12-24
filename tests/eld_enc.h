#pragma once
// A bare AAC-ELD encoder for the tests: one codebook, one step size, written from the
// standard's forward transform so it does not share the decoder's inverse one.
#include "../src/aac_eld.h"
#include "../src/aac_tables.h"
#include <cmath>
struct EldEncoder {
    float hist[2][1920] = {};
    struct W { Bytes b; int n = 0; void put(uint32_t v, int c) { while (c--) { if (!(n & 7)) b.push_back(0); b.back() |= (v >> c & 1) << (7 - (n & 7)); n++; } } };
    static void forward(const float* x, float* X) {
        static std::vector<float> cs; const int N = 960;
        if (cs.empty()) { cs.resize(1920 * 480); for (int n = 0; n < 1920; n++) for (int k = 0; k < 480; k++) cs[n * 480 + k] = float(-2 * cos(2 * 3.14159265358979323846 / N * (n - N + (1 - N / 2) / 2.0) * (k + 0.5))); }
        memset(X, 0, 480 * 4);
        for (int n = 0; n < 1800; n++) { float z = x[n] * kEldWindow480[1799 - n]; for (int k = 0; k < 480; k++) X[k] += z * cs[n * 480 + k]; }
    }
    void spectrum(const float* pcm, int ch, float* X) { // pcm: interleaved stereo in [-1, 1]
        memmove(hist[ch], hist[ch] + 480, 1440 * 4);
        for (int i = 0; i < 480; i++) hist[ch][1440 + i] = pcm[i * 2 + ch] * 32768;
        forward(hist[ch], X);
    }
    Bytes encode(const float* pcm, bool ms) {
        float X[2][480]; spectrum(pcm, 0, X[0]); spectrum(pcm, 1, X[1]);
        if (ms) for (int k = 0; k < 480; k++) { float l = X[0][k], r = X[1][k]; X[0][k] = (l + r) / 2; X[1][k] = (l - r) / 2; }
        W w; w.put(35, 6); w.put(ms ? 2 : 0, 2);
        for (auto& S : X) {
            float peak = 1; for (float v : S) peak = std::max(peak, fabsf(v));
            int sf = std::max(100, 100 + int(ceil(4 * log2(peak / 160000)))); // keeps the escape codes in range
            float step = powf(2, 0.25f * (sf - 100));
            w.put(sf, 8); w.put(11, 4); w.put(31, 5); w.put(4, 5);
            for (int s = 0; s < 35; s++) w.put(kSfCode[60], kSfBits[60]);
            w.put(0, 1);
            for (int i = 0; i < 480; i += 2) {
                int q[2], a[2]; for (int d = 0; d < 2; d++) { q[d] = int(pow(fabsf(S[i + d]) / step, 0.75) + 0.4054); a[d] = std::min(q[d], 16); }
                int c = a[0] * 17 + a[1]; w.put(kCode11[c], kBits11[c]);
                for (int d = 0; d < 2; d++) if (q[d]) w.put(S[i + d] < 0, 1);
                for (int d = 0; d < 2; d++) if (q[d] >= 16) { int n = 4; while (q[d] >= 2 << n) n++; for (int j = 4; j < n; j++) w.put(1, 1); w.put(0, 1); w.put(q[d] - (1 << n), n); }
            }
        }
        return w.b;
    }
};
