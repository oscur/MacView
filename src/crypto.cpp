#include "crypto.h"
#include <intrin.h>
#include <algorithm>

static void check(NTSTATUS s) { if (s < 0) throw Error("Windows cryptography call failed"); }

struct Algs {
    BCRYPT_ALG_HANDLE ecb, cbc, md5, sha1, hmac;
    Algs() {
        check(BCryptOpenAlgorithmProvider(&ecb, BCRYPT_AES_ALGORITHM, nullptr, 0));
        check(BCryptSetProperty(ecb, BCRYPT_CHAINING_MODE, PUCHAR(BCRYPT_CHAIN_MODE_ECB), sizeof(BCRYPT_CHAIN_MODE_ECB), 0));
        check(BCryptOpenAlgorithmProvider(&cbc, BCRYPT_AES_ALGORITHM, nullptr, 0));
        check(BCryptSetProperty(cbc, BCRYPT_CHAINING_MODE, PUCHAR(BCRYPT_CHAIN_MODE_CBC), sizeof(BCRYPT_CHAIN_MODE_CBC), 0));
        check(BCryptOpenAlgorithmProvider(&md5, BCRYPT_MD5_ALGORITHM, nullptr, 0));
        check(BCryptOpenAlgorithmProvider(&sha1, BCRYPT_SHA1_ALGORITHM, nullptr, 0));
        check(BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA1_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_HASH_REUSABLE_FLAG));
    }
};
static Algs& algs() { static Algs a; return a; }

void randomBytes(void* p, size_t n) { check(BCryptGenRandom(nullptr, PUCHAR(p), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG)); }

static void hash(BCRYPT_ALG_HANDLE alg, const void* a, size_t an, const void* b, size_t bn, uint8_t* out, ULONG on) {
    BCRYPT_HASH_HANDLE h;
    check(BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0));
    BCryptHashData(h, PUCHAR(a), ULONG(an), 0);
    if (bn) BCryptHashData(h, PUCHAR(b), ULONG(bn), 0);
    NTSTATUS s = BCryptFinishHash(h, out, on, 0);
    BCryptDestroyHash(h);
    check(s);
}
Key16 md5(const Bytes& d) { Key16 r; hash(algs().md5, d.data(), d.size(), nullptr, 0, r.data(), 16); return r; }
std::array<uint8_t, 20> sha1(const void* a, size_t an, const void* b, size_t bn) {
    std::array<uint8_t, 20> r; hash(algs().sha1, a, an, b, bn, r.data(), 20); return r;
}

Aes::Aes(const uint8_t* key, size_t n, const uint8_t* iv) : cbc_(iv != nullptr) {
    if (iv) memcpy(iv_, iv, 16);
    check(BCryptGenerateSymmetricKey(cbc_ ? algs().cbc : algs().ecb, &key_, nullptr, 0, PUCHAR(key), ULONG(n), 0));
}
Aes::~Aes() { BCryptDestroyKey(key_); }
void Aes::encrypt(uint8_t* d, size_t n) {
    ULONG got; check(BCryptEncrypt(key_, d, ULONG(n), nullptr, cbc_ ? iv_ : nullptr, cbc_ ? 16 : 0, d, ULONG(n), &got, 0));
}
void Aes::decrypt(uint8_t* d, size_t n) {
    ULONG got; check(BCryptDecrypt(key_, d, ULONG(n), nullptr, cbc_ ? iv_ : nullptr, cbc_ ? 16 : 0, d, ULONG(n), &got, 0));
}

HmacSha1::HmacSha1(const uint8_t* k, size_t n) {
    check(BCryptCreateHash(algs().hmac, &hash_, nullptr, 0, PUCHAR(k), ULONG(n), BCRYPT_HASH_REUSABLE_FLAG));
}
HmacSha1::~HmacSha1() { BCryptDestroyHash(hash_); }
std::array<uint8_t, 20> HmacSha1::sign(const void* a, size_t an, const void* b, size_t bn) {
    std::array<uint8_t, 20> r;
    BCryptHashData(hash_, PUCHAR(a), ULONG(an), 0);
    if (bn) BCryptHashData(hash_, PUCHAR(b), ULONG(bn), 0);
    check(BCryptFinishHash(hash_, r.data(), 20, 0));
    return r;
}

// Montgomery arithmetic on little-endian 64-bit limbs.
using Limbs = std::vector<uint64_t>;
static Limbs toLimbs(const Bytes& b, size_t n) {
    Limbs r(n);
    for (size_t i = 0; i < b.size(); i++) {
        size_t bit = (b.size() - 1 - i) * 8;
        if (bit / 64 < n) r[bit / 64] |= uint64_t(b[i]) << (bit % 64);
        else if (b[i]) throw Error("number larger than its modulus");
    }
    return r;
}
static bool geq(const Limbs& a, const Limbs& b) {
    for (size_t i = a.size(); i--;) if (a[i] != b[i]) return a[i] > b[i];
    return true;
}
static void sub(Limbs& a, const Limbs& b) {
    unsigned char c = 0;
    for (size_t i = 0; i < a.size(); i++) c = _subborrow_u64(c, a[i], b[i], &a[i]);
}
static Limbs montMul(const Limbs& a, const Limbs& b, const Limbs& m, uint64_t inv) {
    size_t n = m.size();
    std::vector<uint64_t> t(n + 2);
    auto row = [&](const Limbs& v, uint64_t f) {
        uint64_t carry = 0;
        for (size_t j = 0; j < n; j++) {
            uint64_t hi, lo = _umul128(v[j], f, &hi);
            unsigned char c = _addcarry_u64(0, lo, t[j], &lo); hi += c;
            c = _addcarry_u64(0, lo, carry, &lo); hi += c;
            t[j] = lo; carry = hi;
        }
        unsigned char c = _addcarry_u64(0, t[n], carry, &t[n]);
        t[n + 1] += c;
    };
    for (size_t i = 0; i < n; i++) {
        row(b, a[i]);
        row(m, t[0] * inv);
        for (size_t j = 0; j <= n; j++) t[j] = t[j + 1];
        t[n + 1] = 0;
    }
    Limbs r(t.begin(), t.begin() + n);
    if (t[n] || geq(r, m)) sub(r, m);
    return r;
}
Bytes modExp(const Bytes& base, const Bytes& exp, const Bytes& mod) {
    size_t n = (mod.size() + 7) / 8;
    Limbs m = toLimbs(mod, n);
    if (mod.empty() || !(m[0] & 1)) throw Error("the Mac sent an invalid key-exchange modulus");
    uint64_t inv = 1;
    for (int i = 0; i < 6; i++) inv *= 2 - m[0] * inv;
    inv = 0 - inv;
    Limbs one(n), r2(n);
    one[0] = 1; r2[0] = 1;
    for (size_t i = 0; i < n * 128; i++) { // 2^(128n) mod m, by doubling
        uint64_t top = r2[n - 1] >> 63;
        for (size_t j = n; j-- > 1;) r2[j] = r2[j] << 1 | r2[j - 1] >> 63;
        r2[0] <<= 1;
        if (top || geq(r2, m)) sub(r2, m);
    }
    Limbs b = montMul(toLimbs(base, n), r2, m, inv), acc = montMul(one, r2, m, inv);
    for (uint8_t byte : exp)
        for (int bit = 7; bit >= 0; bit--) {
            acc = montMul(acc, acc, m, inv);
            Limbs t = montMul(acc, b, m, inv); // always done, so timing does not follow the key
            if (byte >> bit & 1) acc.swap(t);
        }
    acc = montMul(acc, one, m, inv);
    Bytes out(mod.size());
    for (size_t i = 0; i < out.size(); i++) {
        size_t bit = (out.size() - 1 - i) * 8;
        out[i] = uint8_t(acc[bit / 64] >> (bit % 64));
    }
    return out;
}
