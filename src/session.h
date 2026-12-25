#pragma once
#include "media_proto.h"
#include "render.h"
#include "audio.h"
#include "files.h"
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>

struct CursorShape { int w = 0, h = 0, hx = 0, hy = 0; Bytes bgra; };

struct SessionConfig {
    std::string host, user, password; int port = 5900;
    int pixelW = 1920, pixelH = 1080, pointW = 1920, pointH = 1080; // the Mac display to ask for
};
struct SessionEvents { // called from the session's threads
    std::function<void(const std::string&)> status;
    std::function<void(const std::string&)> failed; // the session is over
    std::function<void()> firstPicture;
    std::function<void(const std::string&)> moved; // the address did not answer, but the same Mac was reached by this name
    std::function<void(const CursorShape&)> cursor;
    std::function<void(const std::string&)> clipboard; // UTF-8 text from the Mac
    std::function<void(const std::string&)> macName;
    std::function<void(const std::vector<std::string>&)> macDrag;     // files being dragged on the Mac; none when that ends
    std::function<void(uint32_t, const std::string&)> dropFolder;     // where our drag was dropped
    std::function<void(const TransferStatus&)> transfer;
};
struct MediaStats { double mbps = 0; uint64_t lost = 0, packets = 0, audioPackets = 0; };

// One High Performance screen-sharing session: RFB 003.889 control over TCP, picture and sound over UDP.
class Session {
public:
    Session(SessionConfig cfg, SessionEvents ev, Renderer& r, AudioOut& a);
    ~Session();
    // Input, in Mac framebuffer pixels. Mask bits: 1 left, 2 right, 4 middle.
    void pointer(int x, int y, int mask, int clicks = 1);
    void click(int x, int y, int mask, int clicks);
    void scroll(int x, int y, int dx, int dy);
    void key(uint32_t keysym, bool down);
    void sendClipboard(const std::string& utf8);
    MediaStats takeStats();
    // Files. A drag into the Mac is an offer, held-button moves, then a release; the Mac answers with dropFolder.
    bool takesFiles() const { return takesFiles_; }
    void offerDrag(uint32_t token, const std::vector<std::wstring>& paths) { post(dragOffer(token, paths)); }
    void endDrag() { Bytes b(16); b[0] = 0x20; post(b); } // cancels ours, or takes over the Mac's
    FileTransfers& files() { return *files_; }
private:
    bool postBulk(Bytes b);
    std::deque<Bytes> bulk_; std::condition_variable bcv_; // file data, sent when nothing else waits; guarded by om_
    std::unique_ptr<FileTransfers> files_; std::atomic<bool> takesFiles_{false};
    std::string lastSent_; // clipboard text we gave the Mac; guarded by om_
    struct Out { Bytes data; int kind; }; // kind 0 message, 1 pointer move (coalesced), 2 click to be sealed, 3 held-button move (both)
    void run();
    void connectTcp();
    SOCKET dial(const std::string& host, int& err);
    void login();
    void serve();
    void rect(uint32_t enc, int x, int y, int w, int h);
    void layout(const Bytes& b);
    void mediaReply(const Bytes& b);
    void maybeOffer();
    void sendDisplay(bool opening);
    void sendPixelSetup();
    void fallBack();
    void status(const char* s);
    Bytes need(size_t n);
    void skip(size_t n);
    void fill(size_t n);
    void recvAll(uint8_t* p, size_t n);
    void post(Bytes b, int kind = 0);
    void writer();
    void rawSend(const Bytes& b);
    void startMedia();
    void videoLoop();
    void decodeLoop();
    void audioLoop();
    SOCKET udp(int port, int rcvbuf);
    void die(const std::string& why);

    SessionConfig cfg_; SessionEvents ev_; Renderer& ren_; AudioOut& audio_;
    std::atomic<SOCKET> tcp_{INVALID_SOCKET}; sockaddr_storage peer_{}, local_{}; int addrLen_ = 0;
    std::atomic<bool> quit_{false}, dead_{false};
    // incoming
    Bytes in_; size_t inAt_ = 0; std::unique_ptr<Aes> rx_; uint32_t rxSeq_ = 0; Key16 wrap_{};
    // outgoing
    std::mutex om_; std::condition_variable ocv_; std::deque<Out> outq_;
    std::unique_ptr<Aes> tx_, click_; uint32_t txSeq_ = 0;
    // display and stream state, session thread only
    MediaIdentity id_ = MediaIdentity::create();
    bool layoutOk_ = false, portsOk_ = false, offerOut_ = false, loginSwitch_ = false, everPorts_ = false;
    int audioPort_ = 0, videoPort_ = 0; double lastPoll_ = 0, loginUntil_ = 0;
    std::atomic<double> deadline_{0}; std::atomic<int> streamW_{0}, streamH_{0};
    std::map<uint32_t, CursorShape> cursors_;
    // media
    std::atomic<bool> sized_{false}, finalOffer_{false}, flushDecoder_{false}, wantKey_{false}, pictured_{false};
    std::mutex dm_; std::condition_variable dcv_; std::deque<Picture> pics_;
    std::mutex am_; std::vector<uint32_t> acks_; // decoded pictures to acknowledge
    std::atomic<uint64_t> bytes_{0}, packets_{0}, lost_{0}, audioPackets_{0}; double statsAt_ = 0;
    std::atomic<double> videoHeard_{0}; std::atomic<bool> soundHeard_{false};
    std::atomic<bool> videoCame_{false}; double offeredAt_ = 0; int triedSizes_ = 0; // since the last offer
    std::vector<std::thread> threads_;
};
