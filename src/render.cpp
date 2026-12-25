#include "render.h"
#include <d3dcompiler.h>
#include <avrt.h>
#include <algorithm>
#include <cmath>

static const char kShader[] = R"(
cbuffer C : register(b0) { float4 yuvScale; float4 rowR; float4 rowG; float4 rowB; float2 tap; int is444; int p3; };
Texture2D<float> Y : register(t0); Texture2D<float2> U : register(t1); Texture2D<float> V : register(t2);
SamplerState S : register(s0);
struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD; };
VO vs(uint i : SV_VertexID) { VO o; o.uv = float2((i << 1) & 2, i & 2); o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float3 rgb(float2 uv) {
  float3 c; c.x = Y.Sample(S, uv);
  if (is444) c.yz = float2(U.Sample(S, uv).x, V.Sample(S, uv)); else c.yz = U.Sample(S, uv);
  c = float3((c.x - yuvScale.x) * yuvScale.y, (c.yz - 128.0 / 255) * yuvScale.z);
  return float3(dot(rowR.xyz, c), dot(rowG.xyz, c), dot(rowB.xyz, c));
}
float3 lin(float3 c) { c = saturate(c); return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float3 enc(float3 c) { c = saturate(c); return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055; }
float4 ps(VO i) : SV_Target {
  float3 c;
  if (tap.x > 0) c = (rgb(i.uv + tap * float2(1, 1)) + rgb(i.uv + tap * float2(-1, 1)) + rgb(i.uv + tap * float2(1, -1)) + rgb(i.uv - tap)) / 4;
  else c = rgb(i.uv);
  if (p3) c = enc(mul(float3x3(1.2249, -0.2247, 0, -0.0420, 1.0419, 0, -0.0197, -0.0786, 1.0979), lin(c)));
  return float4(c, 1);
})";
struct Constants { float yuv[4], r[4], g[4], b[4], tap[2]; int is444, p3; };

static void hr(HRESULT r, const char* what) { if (FAILED(r)) { logf("d3d: %s failed 0x%08lx", what, r); throw Error(std::string("Graphics setup failed: ") + what); } }

Renderer::Renderer(HWND hwnd) : hwnd_(hwnd) {
    Com<IDXGIFactory2> factory;
    hr(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
    for (UINT i = 0;; i++) { // decoding and drawing on the same card avoids a copy through system memory
        Com<IDXGIAdapter> a;
        if (factory->EnumAdapters(i, &a) != S_OK) break;
        DXGI_ADAPTER_DESC d; a->GetDesc(&d);
        if (d.VendorId == 0x10DE) { adapter_ = a; logf("d3d: using %s", narrow(d.Description).c_str()); break; }
    }
    if (!adapter_) throw Error("No NVIDIA graphics card was found. MacView uses its hardware video decoder.");
    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    hr(D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &want, 1, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_), "D3D11CreateDevice");
    Com<ID3D11Multithread> mt; ctx_.As(&mt); mt->SetMultithreadProtected(TRUE);
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    RECT rc; GetClientRect(hwnd, &rc); bw_ = std::max(1L, rc.right); bh_ = std::max(1L, rc.bottom); sd.Width = bw_; sd.Height = bh_;
    Com<IDXGISwapChain1> s1;
    hr(factory->CreateSwapChainForHwnd(dev_.Get(), hwnd, &sd, nullptr, nullptr, &s1), "CreateSwapChainForHwnd");
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    hr(s1.As(&swap_), "IDXGISwapChain2");
    swap_->SetMaximumFrameLatency(1); wait_ = swap_->GetFrameLatencyWaitableObject();
    auto compile = [](const char* entry, const char* target) {
        Com<ID3DBlob> code, err;
        if (FAILED(D3DCompile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
            logf("shader: %s", err ? static_cast<char*>(err->GetBufferPointer()) : "?"); throw Error("Graphics setup failed: shader");
        }
        return code;
    };
    auto v = compile("vs", "vs_5_0"), p = compile("ps", "ps_5_0");
    hr(dev_->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs_), "vertex shader");
    hr(dev_->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps_), "pixel shader");
    D3D11_SAMPLER_DESC sm{}; sm.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    hr(dev_->CreateSamplerState(&sm, &smp_), "sampler");
    CD3D11_BUFFER_DESC bd(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
    hr(dev_->CreateBuffer(&bd, nullptr, &cb_), "constants");
    statsAt_ = now();
    thread_ = std::thread([this] { loop(); });
}
Renderer::~Renderer() {
    { std::lock_guard<std::mutex> l(m_); quit_ = true; } cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (wait_) CloseHandle(wait_);
}
void Renderer::resized() { { std::lock_guard<std::mutex> l(m_); dirty_ = true; } cv_.notify_all(); }

void Renderer::reportLost(const char* why) {
    if (lost_.exchange(true)) return;
    logf("d3d: graphics device lost %s, reason 0x%08lx", why, dev_->GetDeviceRemovedReason());
    PostMessageW(hwnd_, WM_APP + 9, 0, 0);
}

void Renderer::submit(FramePtr f) {
    videoW = f->width; videoH = f->height;
    std::lock_guard<std::mutex> l(m_);
    double ready = now();
    if (f->first || !haveBase_ || fabs(double(int32_t(f->ts - ts0_))) > 24000 * 30.0) { // a new stream starts a new clock
        haveBase_ = true; ts0_ = f->ts; ticks_ = 0; base_ = ready;
    } else { ticks_ += int32_t(f->ts - ts0_); ts0_ = f->ts; }
    // base_ tracks the quickest delivery seen; how far a picture falls behind it is jitter.
    double lag = ready - ticks_ / 24000;
    if (lag < base_) base_ = lag; else base_ += std::min(lag - base_, 0.00005);
    double jitter = std::min(lag - base_, 0.040);
    margin_ = std::clamp(std::max(jitter + 0.001, margin_ * 0.995), 0.002, 0.040);
    f->due = std::min(base_ + ticks_ / 24000 + margin_, ready + 0.040);
    q_.push_back(std::move(f));
    while (q_.size() > 6) { q_.pop_front(); dropped_++; }
    cv_.notify_all();
}

RECT Renderer::fit(int vw, int vh, int cw, int ch) {
    if (vw <= 0 || vh <= 0 || cw <= 0 || ch <= 0) return {0, 0, cw, ch};
    double s = std::min(double(cw) / vw, double(ch) / vh);
    int w = std::max(1, int(vw * s + 0.5)), h = std::max(1, int(vh * s + 0.5)), x = (cw - w) / 2, y = (ch - h) / 2;
    return {x, y, x + w, y + h};
}

void Renderer::draw(const Frame& f) {
    DeviceLock lock(dev_.Get());
    Com<ID3D11Texture2D> back; Com<ID3D11RenderTargetView> rtv;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(dev_->CreateRenderTargetView(back.Get(), nullptr, &rtv))) return;
    RECT r = fit(f.width, f.height, bw_, bh_);
    Constants c{}; bool full = f.fullRange;
    c.yuv[0] = full ? 0 : 16.f / 255; c.yuv[1] = full ? 1 : 255.f / 219; c.yuv[2] = full ? 1 : 255.f / 224;
    float kr = f.bt709 ? 0.2126f : 0.299f, kb = f.bt709 ? 0.0722f : 0.114f, kg = 1 - kr - kb;
    c.r[0] = c.g[0] = c.b[0] = 1; c.r[2] = 2 * (1 - kr); c.b[1] = 2 * (1 - kb);
    c.g[1] = -2 * kb * (1 - kb) / kg; c.g[2] = -2 * kr * (1 - kr) / kg;
    c.is444 = f.is444; c.p3 = f.p3;
    float ratio = float(f.width) / (r.right - r.left);
    if (ratio > 1.1f) { c.tap[0] = 0.25f / (r.right - r.left); c.tap[1] = 0.25f / (r.bottom - r.top); }
    ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, &c, 0, 0);
    const float black[4] = {0, 0, 0, 1};
    ctx_->ClearRenderTargetView(rtv.Get(), black);
    D3D11_VIEWPORT vp{float(r.left), float(r.top), float(r.right - r.left), float(r.bottom - r.top), 0, 1};
    ctx_->RSSetViewports(1, &vp);
    ctx_->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vs_.Get(), nullptr, 0); ctx_->PSSetShader(ps_.Get(), nullptr, 0);
    ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf()); ctx_->PSSetSamplers(0, 1, smp_.GetAddressOf());
    ID3D11ShaderResourceView* views[3] = {f.srv[0].Get(), f.srv[1].Get(), f.srv[2].Get()};
    ctx_->PSSetShaderResources(0, 3, views);
    ctx_->Draw(3, 0);
    ID3D11ShaderResourceView* none[3] = {}; ctx_->PSSetShaderResources(0, 3, none);
}

void Renderer::loop() {
    DWORD task = 0; HANDLE av = AvSetMmThreadCharacteristicsW(L"Playback", &task);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    for (;;) {
        FramePtr f; bool fresh = false, resize = false;
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait(l, [&] { return quit_ || dirty_ || !q_.empty(); });
            if (quit_) break;
            if (dirty_) { dirty_ = false; resize = true; f = last_; }
            else {
                double left = q_.front()->due - now();
                if (left > 0.0005) {
                    l.unlock();
                    LARGE_INTEGER t; t.QuadPart = -LONGLONG(left * 1e7);
                    if (timer && SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100); else Sleep(1);
                    l.lock();
                }
                if (q_.empty()) continue;
                // Several due at once: show the newest, unless it only just became due.
                while (q_.size() > 1 && q_[1]->due <= now()) { q_.pop_front(); dropped_++; }
                f = q_.front(); q_.pop_front(); last_ = f; fresh = true;
            }
        }
        if (resize) {
            RECT rc; GetClientRect(hwnd_, &rc);
            if (rc.right > 0 && rc.bottom > 0 && (rc.right != bw_ || rc.bottom != bh_)) {
                DeviceLock lock(dev_.Get()); bw_ = rc.right; bh_ = rc.bottom; ctx_->OMSetRenderTargets(0, nullptr, nullptr); ctx_->Flush();
                swap_->ResizeBuffers(0, bw_, bh_, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
            }
        }
        if (!f) continue;
        WaitForSingleObject(wait_, 100);
        draw(*f);
        HRESULT r = swap_->Present(1, 0);
        if (r == DXGI_ERROR_DEVICE_REMOVED || r == DXGI_ERROR_DEVICE_RESET) { reportLost("while drawing"); break; }
        if (fresh && measure) {
            double t = now(); std::lock_guard<std::mutex> l(m_);
            if (lastShown_ > 0) gaps_.push_back(float((t - lastShown_) * 1000));
            lat_.push_back(float((t - f->arrived) * 1000)); lastShown_ = t;
        }
    }
    if (timer) CloseHandle(timer);
    if (av) AvRevertMmThreadCharacteristics(av);
}

RenderStats Renderer::takeStats() {
    std::lock_guard<std::mutex> l(m_);
    RenderStats s; double t = now(); s.shown = lat_.size(); s.dropped = dropped_; s.bufferMs = margin_ * 1000;
    s.fps = lat_.size() / std::max(0.001, t - statsAt_);
    for (float x : lat_) s.latencyMs += x / lat_.size();
    if (!gaps_.empty()) { std::sort(gaps_.begin(), gaps_.end()); s.gapP99Ms = gaps_[size_t(gaps_.size() * 0.99)]; }
    gaps_.clear(); lat_.clear(); statsAt_ = t; dropped_ = 0;
    return s;
}

bool Renderer::snapshot(std::vector<uint8_t>& out, int& w, int& h) {
    FramePtr f; { std::lock_guard<std::mutex> l(m_); f = last_; }
    if (!f) return false;
    Com<ID3D11Texture2D> back, st;
    std::lock_guard<std::mutex> l(m_); // holds off the render loop between frames
    draw(*f);
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    D3D11_TEXTURE2D_DESC d; back->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (FAILED(dev_->CreateTexture2D(&d, nullptr, &st))) return false;
    ctx_->CopyResource(st.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    w = d.Width; h = d.Height; out.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; y++) memcpy(&out[size_t(y) * w * 4], static_cast<uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
    ctx_->Unmap(st.Get(), 0);
    return true;
}
