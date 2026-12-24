#include "util.h"
#include <cstdarg>
#include <mutex>

double now() {
    static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return double(c.QuadPart) / freq;
}
std::wstring dataDir() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring dir = (n && n < MAX_PATH ? std::wstring(buf) : std::wstring(L".")) + L"\\MacView";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}
void logf(const char* fmt, ...) {
    static std::mutex m;
    static FILE* f = _wfsopen((dataDir() + L"\\macview.log").c_str(), L"w", 0x20 /* _SH_DENYWR */);
    static const double start = now();
    std::lock_guard<std::mutex> lock(m);
    if (!f) return;
    fprintf(f, "%9.3f  ", now() - start);
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a);
    fputc('\n', f); fflush(f);
}
std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n); return w;
}
std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr); return s;
}
