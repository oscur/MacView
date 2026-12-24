#pragma once
#include <atomic>
#include "util.h"
#include <d3d11_4.h>
#include <wrl/client.h>
#include <functional>
#include <memory>
#include <mutex>

template <class T> using Com = Microsoft::WRL::ComPtr<T>;

// A decoded picture on the GPU: Y, U, V planes (4:4:4) or Y, UV (4:2:0).
struct Frame {
    int width = 0, height = 0; bool is444 = false, fullRange = true, bt709 = true, p3 = false;
    int bitDepth = 8;
    Com<ID3D11Texture2D> tex[3]; Com<ID3D11ShaderResourceView> srv[3];
    void* cuda[3] = {};
    uint32_t ts = 0; double arrived = 0, due = 0; bool first = false;
};
using FramePtr = std::shared_ptr<Frame>;

// HEVC on the NVIDIA driver's own decoder (nvcuvid.dll); nothing is bundled.
class Decoder {
public:
    Decoder(ID3D11Device* device, IDXGIAdapter* adapter, std::function<void(FramePtr)> onFrame);
    ~Decoder();
    bool decode(const Bytes& annexB, uint32_t ts, double arrived); // false when the picture failed
    void setVisible(int w, int h); // the display's size, to trim coding padding the stream does not declare
    void flush();
    static std::atomic<bool> testFault; // makes every picture fail, as a graphics driver fault does; for tests
private:
    struct Impl; std::unique_ptr<Impl> d;
};
