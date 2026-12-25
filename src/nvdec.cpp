#include "nvdec.h"
#include <atomic>

// Declarations of the parts of NVIDIA's public CUDA and NVDECODE interfaces used here.
namespace {
#define CU __stdcall
typedef unsigned long ulong_t;
struct VideoFormat {
    int codec; unsigned frNum, frDen;
    uint8_t progressive, depthLuma, depthChroma, minSurfaces;
    unsigned codedW, codedH; int left, top, right, bottom; int chroma; unsigned bitrate; int darX, darY;
    uint8_t fmtBits, primaries, transfer, matrix; unsigned seqLen;
};
struct CreateInfo {
    ulong_t width, height, surfaces; int codec, chroma; ulong_t flags, depthMinus8, intraOnly, maxW, maxH, r1;
    short daL, daT, daR, daB; int outFormat, deinterlace; ulong_t targetW, targetH, outSurfaces; void* lock;
    short trL, trT, trR, trB; ulong_t histogram, features, r2[3];
};
struct Caps {
    int codec, chroma; unsigned depthMinus8, r1[3]; uint8_t supported, engines; uint16_t outMask;
    unsigned maxW, maxH, maxMb; uint16_t minW, minH; uint8_t hist, histDepth; uint16_t histBins; uint8_t stats, r4[3]; unsigned r3[9];
};
struct ProcParams {
    int progressive, second, topFirst, unpaired; unsigned rf, rz; uint64_t rawIn; unsigned rawInPitch, rawInFmt;
    uint64_t rawOut; unsigned rawOutPitch, r1; void* stream; unsigned r[46]; void* hist; void* ext;
};
struct Packet { ulong_t flags, size; const uint8_t* payload; long long ts; };
struct ParserParams {
    int codec; unsigned maxSurfaces, clock, errorThreshold, displayDelay, bits, r1[4]; void* user;
    int (CU* sequence)(void*, VideoFormat*); int (CU* picture)(void*, int*); int (CU* display)(void*, void*);
    void* opPoint; void* sei; void* r2[5]; void* ext;
};
struct Copy2D {
    size_t srcX, srcY; int srcType; const void* srcHost; uint64_t srcDev; void* srcArr; size_t srcPitch;
    size_t dstX, dstY; int dstType; void* dstHost; uint64_t dstDev; void* dstArr; size_t dstPitch; size_t w, h;
};
struct Api {
    int (CU* init)(unsigned); int (CU* d3dDevice)(int*, void*); int (CU* ctxCreate)(void**, unsigned, int);
    int (CU* ctxDestroy)(void*); int (CU* push)(void*); int (CU* pop)(void**);
    int (CU* reg)(void**, void*, unsigned); int (CU* unreg)(void*);
    int (CU* map)(unsigned, void**, void*); int (CU* unmap)(unsigned, void**, void*);
    int (CU* mappedArray)(void**, void*, unsigned, unsigned); int (CU* copy)(const Copy2D*); int (CU* sync)();
    int (CU* caps)(Caps*); int (CU* create)(void**, CreateInfo*); int (CU* destroy)(void*);
    int (CU* decode)(void*, int*); int (CU* mapFrame)(void*, int, uint64_t*, unsigned*, ProcParams*); int (CU* unmapFrame)(void*, uint64_t);
    int (CU* parserCreate)(void**, ParserParams*); int (CU* parse)(void*, Packet*); int (CU* parserDestroy)(void*);
    Api() {
        HMODULE c = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE v = LoadLibraryExW(L"nvcuvid.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!c || !v) throw Error("NVIDIA's video decoder was not found. MacView needs an NVIDIA graphics card and driver.");
        auto get = [](HMODULE m, auto& f, const char* n) {
            f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(GetProcAddress(m, n));
            if (!f) throw Error(std::string("The NVIDIA driver is too old: it lacks ") + n);
        };
        get(c, init, "cuInit"); get(c, d3dDevice, "cuD3D11GetDevice"); get(c, ctxCreate, "cuCtxCreate_v2"); get(c, ctxDestroy, "cuCtxDestroy_v2");
        get(c, push, "cuCtxPushCurrent_v2"); get(c, pop, "cuCtxPopCurrent_v2"); get(c, reg, "cuGraphicsD3D11RegisterResource");
        get(c, unreg, "cuGraphicsUnregisterResource"); get(c, map, "cuGraphicsMapResources"); get(c, unmap, "cuGraphicsUnmapResources");
        get(c, mappedArray, "cuGraphicsSubResourceGetMappedArray"); get(c, copy, "cuMemcpy2D_v2"); get(c, sync, "cuCtxSynchronize");
        get(v, caps, "cuvidGetDecoderCaps"); get(v, create, "cuvidCreateDecoder"); get(v, destroy, "cuvidDestroyDecoder");
        get(v, decode, "cuvidDecodePicture"); get(v, mapFrame, "cuvidMapVideoFrame64"); get(v, unmapFrame, "cuvidUnmapVideoFrame64");
        get(v, parserCreate, "cuvidCreateVideoParser"); get(v, parse, "cuvidParseVideoData"); get(v, parserDestroy, "cuvidDestroyVideoParser");
    }
};
Api& api() { static Api a; return a; }
static_assert(sizeof(VideoFormat) == 64 && sizeof(Caps) == 88 && sizeof(Copy2D) == 128);
}

struct Decoder::Impl {
    Com<ID3D11Device> dev; std::function<void(FramePtr)> onFrame;
    void *ctx = nullptr, *parser = nullptr, *dec = nullptr;
    VideoFormat fmt{}; int w = 0, h = 0; bool failed = false, first = true;
    uint32_t ts = 0; double arrived = 0;
    // Frames are recycled once the renderer lets go. The pool may outlive the decoder's last
    // frame but not its CUDA context, so handles are only released with the context current.
    std::vector<FramePtr> pool;

    void ck(int r, const char* what) { if (r) { logf("nvdec: %s failed (%d)", what, r); throw Error(std::string("GPU video decode failed at ") + what); } }

    static int CU onSequence(void* u, VideoFormat* f) { return static_cast<Impl*>(u)->sequence(*f); }
    static int CU onPicture(void* u, int* p) { return static_cast<Impl*>(u)->picture(p); }

    int visW = 0, visH = 0;
    int sequence(VideoFormat f) {
        try {
            if (int e = f.right - f.left - visW; visW && e > 0 && e < 64) f.right -= e;
            if (int e = f.bottom - f.top - visH; visH && e > 0 && e < 64) f.bottom -= e;
            int nw = f.right - f.left, nh = f.bottom - f.top;
            logf("nvdec: HEVC %dx%d (coded %ux%u) chroma %d, %d-bit, primaries %d transfer %d matrix %d range %d", nw, nh, f.codedW, f.codedH,
                 f.chroma, f.depthLuma + 8, f.primaries, f.transfer, f.matrix, f.fmtBits >> 3 & 1);
            unsigned surfaces = std::max<unsigned>(f.minSurfaces, 4) + 2;
            if (dec && !memcmp(&f, &fmt, offsetof(VideoFormat, bitrate))) return int(surfaces);
            if (f.chroma != 1 && f.chroma != 3) throw Error("The Mac sent a colour format this app does not handle");
            Caps c{}; c.codec = 8; c.chroma = f.chroma; c.depthMinus8 = f.depthLuma;
            ck(api().caps(&c), "cuvidGetDecoderCaps");
            if (!c.supported || f.codedW > c.maxW || f.codedH > c.maxH)
                throw Error("This NVIDIA card cannot decode the Mac's 4:4:4 HEVC video (an RTX 20-series or newer card is needed)");
            if (dec) { api().destroy(dec); dec = nullptr; }
            dropPool();
            fmt = f; w = nw; h = nh;
            CreateInfo ci{}; ci.width = f.codedW; ci.height = f.codedH; ci.surfaces = surfaces; ci.codec = 8; ci.chroma = f.chroma;
            ci.flags = 4; ci.depthMinus8 = f.depthLuma; ci.maxW = f.codedW; ci.maxH = f.codedH;
            ci.daL = short(f.left); ci.daT = short(f.top); ci.daR = short(f.right); ci.daB = short(f.bottom);
            ci.outFormat = (f.chroma == 3 ? 2 : 0) + (f.depthLuma ? 1 : 0);
            ci.targetW = (nw + 1) & ~1; ci.targetH = (nh + 1) & ~1; ci.outSurfaces = 2;
            ck(api().create(&dec, &ci), "cuvidCreateDecoder");
            first = true;
            return int(surfaces);
        } catch (std::exception& e) { logf("nvdec: %s", e.what()); error = e.what(); failed = true; return 0; }
    }
    std::string error;

    FramePtr takeFrame() {
        for (auto& f : pool) if (f.use_count() == 1) return f;
        if (pool.size() >= 12) return nullptr;
        auto f = std::make_shared<Frame>(); DeviceLock lock(dev.Get());
        f->width = w; f->height = h; f->is444 = fmt.chroma == 3; f->bitDepth = fmt.depthLuma + 8;
        f->fullRange = fmt.fmtBits >> 3 & 1; f->bt709 = fmt.matrix != 5 && fmt.matrix != 6; f->p3 = fmt.primaries == 12 || fmt.primaries == 11;
        bool deep = fmt.depthLuma > 0; int planes = f->is444 ? 3 : 2;
        int W = (w + 1) & ~1, H = (h + 1) & ~1;
        for (int i = 0; i < planes; i++) {
            bool uv = !f->is444 && i;
            D3D11_TEXTURE2D_DESC t{}; t.Width = uv ? W / 2 : W; t.Height = uv ? H / 2 : H; t.MipLevels = t.ArraySize = 1;
            t.Format = uv ? (deep ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM) : (deep ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM);
            t.SampleDesc.Count = 1; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(dev->CreateTexture2D(&t, nullptr, &f->tex[i])) || FAILED(dev->CreateShaderResourceView(f->tex[i].Get(), nullptr, &f->srv[i])))
                throw Error("Could not create a video texture");
            ck(api().reg(&f->cuda[i], f->tex[i].Get(), 0), "cuGraphicsD3D11RegisterResource");
        }
        pool.push_back(f);
        return f;
    }
    void dropPool() {
        if (pool.empty()) return;
        DeviceLock lock(dev.Get());
        for (auto& f : pool) for (auto& r : f->cuda) if (r) { api().unreg(r); r = nullptr; }
        pool.clear();
    }
    // The Mac sends no reordered pictures, so each is shown as soon as it is decoded rather
    // than when the parser's display queue releases it, which would cost a frame of delay.
    int picture(int* params) {
        try {
            if (!dec) return 0;
            ck(api().decode(dec, params), "cuvidDecodePicture");
            FramePtr f = takeFrame();
            if (!f) return 1; // the renderer is behind; the reference is decoded, only the showing is skipped
            uint64_t src = 0; unsigned pitch = 0; ProcParams pp{}; pp.progressive = 1;
            ck(api().mapFrame(dec, params[2], &src, &pitch, &pp), "cuvidMapVideoFrame");
            int planes = f->is444 ? 3 : 2, bytes = f->bitDepth > 8 ? 2 : 1, W = (w + 1) & ~1, H = (h + 1) & ~1;
            int r;
            { DeviceLock lock(dev.Get());
            r = api().map(planes, f->cuda, nullptr);
            for (int i = 0; !r && i < planes; i++) {
                Copy2D c{}; c.srcType = 2; c.srcDev = src + uint64_t(pitch) * H * i; c.srcPitch = pitch; c.dstType = 3;
                r = api().mappedArray(&c.dstArr, f->cuda[i], 0, 0);
                c.w = size_t(W) * bytes; c.h = !f->is444 && i ? H / 2 : H;
                if (!r) r = api().copy(&c);
            }
            api().unmap(planes, f->cuda, nullptr); }
            if (int e = api().sync(); !r) r = e; // a copy within the card returns before it is done, and the decoder reuses its buffer
            api().unmapFrame(dec, src);
            if (testFault) r = 999;
            ck(r, "copying the picture");
            f->ts = ts; f->arrived = arrived; f->first = first; first = false;
            onFrame(f);
            return 1;
        } catch (std::exception& e) { error = e.what(); failed = true; return 0; }
    }
    void makeParser() {
        ParserParams p{}; p.codec = 8; p.maxSurfaces = 1; p.errorThreshold = 100; p.displayDelay = 0; p.user = this;
        p.sequence = onSequence; p.picture = onPicture;
        ck(api().parserCreate(&parser, &p), "cuvidCreateVideoParser");
    }
};

std::atomic<bool> Decoder::testFault{false};
Decoder::Decoder(ID3D11Device* device, IDXGIAdapter* adapter, std::function<void(FramePtr)> cb) : d(std::make_unique<Impl>()) {
    d->dev = device; d->onFrame = std::move(cb);
    int cudaDev = 0;
    d->ck(api().init(0), "cuInit");
    d->ck(api().d3dDevice(&cudaDev, adapter), "cuD3D11GetDevice");
    d->ck(api().ctxCreate(&d->ctx, 4 /* block instead of spinning */, cudaDev), "cuCtxCreate");
    d->makeParser();
    void* old; api().pop(&old);
}
Decoder::~Decoder() {
    api().push(d->ctx);
    if (d->parser) api().parserDestroy(d->parser);
    if (d->dec) api().destroy(d->dec);
    d->dropPool();
    void* old; api().pop(&old);
    api().ctxDestroy(d->ctx);
}
bool Decoder::decode(const Bytes& b, uint32_t ts, double arrived) {
    d->ts = ts; d->arrived = arrived; d->failed = false; d->error.clear();
    api().push(d->ctx);
    Packet p{}; p.flags = 8 /* ENDOFPICTURE */ | 2; p.size = ulong_t(b.size()); p.payload = b.data(); p.ts = ts;
    int r = api().parse(d->parser, &p);
    void* old; api().pop(&old);
    if (d->error.rfind("This NVIDIA", 0) == 0 || d->error.rfind("The Mac sent", 0) == 0) throw Error(d->error);
    return !r && !d->failed;
}
void Decoder::setVisible(int w, int h) { d->visW = w; d->visH = h; }
void Decoder::flush() { // before a new stream: forget every reference
    api().push(d->ctx);
    if (d->parser) { api().parserDestroy(d->parser); d->parser = nullptr; }
    d->makeParser();
    void* old; api().pop(&old);
}
