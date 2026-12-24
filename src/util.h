#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>
#include <array>

using Bytes = std::vector<uint8_t>;
using Key16 = std::array<uint8_t, 16>;
using MasterKey = std::array<uint8_t, 46>;

struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

inline uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
inline void wr16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
inline void wr32(uint8_t* p, uint32_t v) { wr16(p, v >> 16); wr16(p + 2, v); }
inline void put8(Bytes& b, uint32_t v) { b.push_back(uint8_t(v)); }
inline void put16(Bytes& b, uint32_t v) { put8(b, v >> 8); put8(b, v); }
inline void put32(Bytes& b, uint32_t v) { put16(b, v >> 16); put16(b, v); }
inline void put64(Bytes& b, uint64_t v) { put32(b, uint32_t(v >> 32)); put32(b, uint32_t(v)); }
inline void put(Bytes& b, const void* p, size_t n) { auto c = static_cast<const uint8_t*>(p); b.insert(b.end(), c, c + n); }

// Seconds on the performance counter.
double now();
// Appends a line to %LOCALAPPDATA%\MacView\macview.log. Never pass credentials or typed keys.
void logf(const char* fmt, ...);
std::wstring dataDir();
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
