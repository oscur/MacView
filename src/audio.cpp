#include "audio.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <wrl/client.h>
#include <algorithm>
using Microsoft::WRL::ComPtr;
static constexpr size_t kCap = 48000, kTarget = 48 * 30, kMax = 48 * 90; // frames: 30 ms kept, 90 ms at most

AudioOut::AudioOut() : ring_(kCap * 2) { t_ = std::thread([this] { loop(); }); }
AudioOut::~AudioOut() { quit_ = true; t_.join(); }

void AudioOut::write(const float* s, int n) {
    std::lock_guard<std::mutex> l(m_);
    if (count_ + n > kMax) { size_t drop = count_ + n - kTarget; r_ = (r_ + drop) % kCap; count_ -= std::min(count_, drop); }
    size_t w = (r_ + count_) % kCap;
    for (int i = 0; i < n; i++, w = (w + 1) % kCap) { ring_[w * 2] = s[i * 2]; ring_[w * 2 + 1] = s[i * 2 + 1]; }
    count_ += n;
}
void AudioOut::loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!quit_) { play(); for (int i = 0; i < 10 && !quit_; i++) Sleep(50); } // the device went away or changed
    CoUninitialize();
}
void AudioOut::play() {
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioClient> cl; ComPtr<IAudioRenderClient> rc;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &cl))) return;
    WAVEFORMATEX f{}; f.wFormatTag = 3 /* IEEE float */; f.nChannels = 2; f.nSamplesPerSec = 48000; f.wBitsPerSample = 32; f.nBlockAlign = 8; f.nAvgBytesPerSec = 384000;
    HRESULT h = cl->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 200000, 0, &f, nullptr);
    if (FAILED(h)) { logf("audio: Initialize failed 0x%08lx", h); return; }
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); UINT32 size = 0;
    LPWSTR id = nullptr; dev->GetId(&id); std::wstring mine = id ? id : L""; CoTaskMemFree(id);
    if (SUCCEEDED(cl->SetEventHandle(ev)) && SUCCEEDED(cl->GetBufferSize(&size)) && SUCCEEDED(cl->GetService(IID_PPV_ARGS(&rc))) && SUCCEEDED(cl->Start())) {
        DWORD task = 0; HANDLE av = AvSetMmThreadCharacteristicsW(L"Audio", &task);
        double check = now();
        while (!quit_) {
            WaitForSingleObject(ev, 100);
            if (now() - check > 1) { // follow a change of the default device
                check = now(); ComPtr<IMMDevice> d; LPWSTR cur = nullptr;
                if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eMultimedia, &d)) && SUCCEEDED(d->GetId(&cur))) { bool same = mine == cur; CoTaskMemFree(cur); if (!same) break; }
            }
            UINT32 pad = 0; if (FAILED(cl->GetCurrentPadding(&pad))) break;
            UINT32 want = size - pad; BYTE* p;
            if (!want) continue;
            if (FAILED(rc->GetBuffer(want, &p))) break;
            float* o = reinterpret_cast<float*>(p); memset(o, 0, size_t(want) * 8);
            {
                std::lock_guard<std::mutex> l(m_);
                if (!primed_ && count_ >= kTarget) primed_ = true;
                if (primed_) {
                    size_t n = std::min<size_t>(want, count_);
                    for (size_t i = 0; i < n; i++, r_ = (r_ + 1) % kCap) if (!muted) { o[i * 2] = ring_[r_ * 2]; o[i * 2 + 1] = ring_[r_ * 2 + 1]; }
                    count_ -= n;
                    if (n < want) primed_ = false; // ran dry: build the cushion up again
                }
            }
            rc->ReleaseBuffer(want, 0);
        }
        if (av) AvRevertMmThreadCharacteristics(av);
        cl->Stop();
    }
    CloseHandle(ev);
}
