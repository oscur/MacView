#pragma once
#include "util.h"
// AAC-ELD as a Mac's screen sharing sends it: 48 kHz stereo, 480-sample frames,
// no SBR, no error-resilience tools (AudioSpecificConfig F8 E6 50 00).
class AacEld {
public:
    static constexpr int kFrame = 480;
    AacEld();
    // Decodes one access unit to 480 interleaved stereo frames in [-1, 1].
    // Returns false (and conceals with the previous overlap) for a corrupt unit.
    bool decode(const uint8_t* p, size_t n, float* out);
    void reset();
    // Exposed for the self-test: one channel's spectrum to 480 samples.
    void synth(int ch, const float* spec, float* out, int stride);
private:
    float overlap_[2][1440] = {};
    uint32_t noise_ = 1;
};
