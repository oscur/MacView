#pragma once
#include "crypto.h"
#include <map>
#include <memory>

// ---- The media offer (message 0x1c) ----
struct MediaIdentity { // one per session; every offer of the session carries it
    uint8_t uuid[16];
    uint32_t audioSsrc, videoSsrc;
    MasterKey audioOut, audioIn, videoOut, videoIn; // out = us to the Mac
    static MediaIdentity create();
};
Bytes mediaOffer(const MediaIdentity& id, int width, int height);

// ---- SRTP / SRTCP: AES-256-CTR, HMAC-SHA1-80 (RFC 3711, RFC 6188) ----
class SrtpKeys {
public:
    SrtpKeys(const MasterKey& master, uint8_t label); // label 0 = RTP, 3 = RTCP
    void crypt(uint32_t ssrc, uint64_t index, uint8_t* p, size_t n);
    std::array<uint8_t, 20> tag(const void* a, size_t an, const void* b = nullptr, size_t bn = 0) { return mac_->sign(a, an, b, bn); }
    uint8_t salt[14];
    Bytes cipherKey, authKey;
private:
    std::unique_ptr<Aes> aes_;
    std::unique_ptr<HmacSha1> mac_;
    Bytes stream_;
};
struct RtpPacket {
    uint8_t type; bool marker, refresh; uint16_t seq; uint32_t ts, ssrc;
    const uint8_t* payload; size_t size;
};
class SrtpReceiver {
public:
    explicit SrtpReceiver(const MasterKey& k) : rtp_(k, 0), rtcp_(k, 3) {}
    enum Result { Rtp, Rtcp, Bad };
    Result open(uint8_t* p, size_t n, RtpPacket& out); // decrypts in place
private:
    SrtpKeys rtp_, rtcp_;
    std::map<uint32_t, uint64_t> last_; // ssrc -> highest index
};
class SrtcpSender {
public:
    explicit SrtcpSender(const MasterKey& k) : keys_(k, 3) {}
    Bytes seal(Bytes report);
private:
    SrtpKeys keys_; uint32_t index_ = 0;
};

// ---- RTCP bodies ----
Bytes rtcpReceiverReport(uint32_t ssrc);
Bytes rtcpPli(uint32_t ssrc, uint32_t mediaSsrc);
Bytes rtcpRefresh(uint32_t ssrc, uint32_t mediaSsrc, int w, int h);
Bytes rtcpAck(uint32_t ssrc, uint32_t timestamp);

// The RCTL report the Mac's rate controller runs on.
class RateFeedback {
public:
    void packet(uint32_t ts, double at);
    Bytes report(uint32_t ssrc, double at) const;
    bool ready() const { return any_; }
private:
    bool any_ = false; uint32_t lastTs_ = 0, prevTs_ = 0, received_ = 0; double lastAt_ = 0, firstAt_ = 0, ticks_ = 0, shortAvg_ = 0, longAvg_ = 0, delay_ = 0;
};

// ---- RTP payloads to whole HEVC pictures (Annex B) ----
struct Picture { Bytes data; uint32_t ts = 0; bool key = false; double firstAt = 0, doneAt = 0; };
class Depacketizer {
public:
    // Returns true when `out` holds a picture the decoder can go on from.
    bool push(const RtpPacket& p, double at, Picture& out);
    bool waiting() const { return waiting_; }  // needs a refresh picture or keyframe
    bool haveKey() const { return haveKey_; }
    void needKey() { waiting_ = true; haveKey_ = false; }
    uint64_t lost = 0;
private:
    void nal(const uint8_t* p, size_t n);
    void reset(uint32_t ts, double at);
    bool any_ = false, damaged_ = false, inFragment_ = false, refresh_ = false;
    bool waiting_ = true, haveKey_ = false;
    uint16_t next_ = 0;
    Picture cur_;
};
