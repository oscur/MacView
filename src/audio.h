#pragma once
#include "util.h"
#include <atomic>
#include <mutex>
#include <thread>
// Plays 48 kHz stereo float through the default Windows device, holding a small jitter buffer.
class AudioOut {
public:
    AudioOut(); ~AudioOut();
    void write(const float* stereo, int frames);
    std::atomic<bool> muted{false};
private:
    void loop();
    void play();
    std::mutex m_; std::vector<float> ring_; size_t r_ = 0, count_ = 0; bool primed_ = false;
    std::atomic<bool> quit_{false}; std::thread t_;
};
