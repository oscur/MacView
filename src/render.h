#pragma once
#include "nvdec.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <thread>

struct RenderStats { double fps = 0, latencyMs = 0, bufferMs = 0, gapP99Ms = 0; uint64_t shown = 0, dropped = 0; };

// Owns the D3D11 device and the swap chain, and paces pictures out by the Mac's own timestamps.
class Renderer {
public:
    explicit Renderer(HWND hwnd);
    ~Renderer();
    ID3D11Device* device() { return dev_.Get(); }
    IDXGIAdapter* adapter() { return adapter_.Get(); }
    void submit(FramePtr f);   // any thread
    void resized();            // any thread
    bool deviceLost() { return FAILED(dev_->GetDeviceRemovedReason()); }
    void reportLost(const char* why); // any thread; tells the window once
    RenderStats takeStats();   // since the last call
    std::atomic<int> videoW{0}, videoH{0};
    std::atomic<bool> measure{true}; // keep the timings takeStats needs
    static RECT fit(int vw, int vh, int cw, int ch); // the letterboxed picture inside a client area
    bool snapshot(std::vector<uint8_t>& bgra, int& w, int& h); // of the last frame drawn; for tests
private:
    void loop();
    void draw(const Frame& f);
    HWND hwnd_;
    Com<IDXGIAdapter> adapter_; Com<ID3D11Device> dev_; Com<ID3D11DeviceContext> ctx_;
    Com<IDXGISwapChain2> swap_; HANDLE wait_ = nullptr;
    Com<ID3D11VertexShader> vs_; Com<ID3D11PixelShader> ps_; Com<ID3D11SamplerState> smp_; Com<ID3D11Buffer> cb_;
    std::mutex m_; std::condition_variable cv_; std::deque<FramePtr> q_; FramePtr last_;
    bool quit_ = false, dirty_ = false; int bw_ = 0, bh_ = 0;
    // pacing: Mac timestamp -> local clock
    bool haveBase_ = false; uint32_t ts0_ = 0; double base_ = 0, margin_ = 0.004, ticks_ = 0;
    std::vector<float> gaps_, lat_; double lastShown_ = 0; uint64_t dropped_ = 0; double statsAt_ = 0;
    std::atomic<bool> lost_{false};
    std::thread thread_;
};
