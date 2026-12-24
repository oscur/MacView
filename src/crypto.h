#pragma once
#include "util.h"
#include <bcrypt.h>

void randomBytes(void* p, size_t n);
Key16 md5(const Bytes& data);
std::array<uint8_t, 20> sha1(const void* a, size_t an, const void* b = nullptr, size_t bn = 0);

class Aes {
public:
    // cbc keeps its chain across calls; without it each block stands alone (ECB).
    Aes(const uint8_t* key, size_t keyLen, const uint8_t* iv = nullptr);
    ~Aes();
    Aes(const Aes&) = delete;
    Aes& operator=(const Aes&) = delete;
    void encrypt(uint8_t* data, size_t n);
    void decrypt(uint8_t* data, size_t n);
private:
    BCRYPT_KEY_HANDLE key_ = nullptr;
    bool cbc_;
    uint8_t iv_[16] = {};
};

class HmacSha1 {
public:
    explicit HmacSha1(const uint8_t* key, size_t n);
    ~HmacSha1();
    HmacSha1(const HmacSha1&) = delete;
    HmacSha1& operator=(const HmacSha1&) = delete;
    std::array<uint8_t, 20> sign(const void* a, size_t an, const void* b = nullptr, size_t bn = 0);
private:
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

// base^exp mod m, all big-endian; the result is as long as m. m must be odd.
Bytes modExp(const Bytes& base, const Bytes& exp, const Bytes& m);
