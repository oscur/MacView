#include "files.h"
#include "zlib_lite.h"
#include <algorithm>
#include <map>

namespace {
constexpr size_t kPiece = 65536, kInboxLimit = 16 << 20;
constexpr uint64_t kMacEpoch = 9561628800ull; // seconds from 1601 (Windows) to 1904 (the Mac's dates)
enum { Fetch = 1, Destination = 2, Stop = 5, Summary = 100, Item = 101, Data = 102, Packed = 103, End = 104, Received = 200 };

struct Cancelled {};
struct File { HANDLE h = INVALID_HANDLE_VALUE; ~File() { close(); } void close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; } explicit operator bool() const { return h != INVALID_HANDLE_VALUE; } };
struct Entry { std::wstring path, name; int depth; bool dir; uint64_t size; FILETIME made, changed, read; };

std::wstring longPath(const std::wstring& p) { return p.starts_with(L"\\\\?\\") ? p : p.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + p.substr(2) : L"\\\\?\\" + p; }
std::wstring leaf(const std::wstring& p) { return p.substr(p.find_last_of(L'\\') + 1); }
uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) << 32 | rd32(p + 4); }
Bytes message(uint32_t id, int command, const Bytes& fields = {}) {
    Bytes b = {0x22, 0}; put32(b, uint32_t(fields.size() + 8)); put16(b, 1); put16(b, command); put32(b, id); put(b, fields.data(), fields.size()); return b;
}
Bytes pathFields(uint32_t first, const std::string& path) { Bytes f; put32(f, first); put32(f, 0); put16(f, uint32_t(path.size())); put(f, path.data(), path.size()); put8(f, 0); return f; }
void putDate(Bytes& b, const FILETIME& t) {
    uint64_t v = uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime, s = v / 10000000, base = kMacEpoch;
    if (s < base) { b.resize(b.size() + 8); return; }
    s -= base; put16(b, uint32_t(s >> 32)); put32(b, uint32_t(s)); put16(b, uint32_t(v % 10000000 * 65536 / 10000000));
}
bool getDate(const uint8_t* p, FILETIME& t) {
    uint64_t s = uint64_t(rd16(p)) << 32 | rd32(p + 2); if (!s) return false;
    uint64_t v = (s + kMacEpoch) * 10000000 + uint64_t(rd16(p + 6)) * 10000000 / 65536; t = {DWORD(v), DWORD(v >> 32)}; return true;
}
bool isLink(const WIN32_FIND_DATAW& f) { return f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsReparseTagNameSurrogate(f.dwReserved0); }
void scan(const std::wstring& path, int depth, std::vector<Entry>& out, size_t& skipped, const std::atomic<bool>& cancel) {
    if (cancel) throw Cancelled{};
    WIN32_FIND_DATAW f; HANDLE h = FindFirstFileExW(longPath(path).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) throw Error("it could not be read");
    FindClose(h);
    if (isLink(f)) { skipped++; return; }
    bool dir = f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    out.push_back({path, leaf(path), depth, dir, dir ? 0 : uint64_t(f.nFileSizeHigh) << 32 | f.nFileSizeLow, f.ftCreationTime, f.ftLastWriteTime, f.ftLastAccessTime});
    if (!dir) return;
    h = FindFirstFileExW((longPath(path) + L"\\*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) throw Error("a folder in it could not be read");
    std::vector<std::wstring> names; do names.push_back(f.cFileName); while (FindNextFileW(h, &f)); FindClose(h);
    for (auto& n : names) if (n != L"." && n != L"..") scan(path + L"\\" + n, depth + 1, out, skipped, cancel);
}
std::wstring size(uint64_t n) { wchar_t b[40]; if (n < 1000000) swprintf(b, 40, L"%llu KB", (n + 999) / 1000); else if (n < 1000000000) swprintf(b, 40, L"%.1f MB", n / 1e6); else swprintf(b, 40, L"%.2f GB", n / 1e9); return b; }
}

void removeTree(const std::wstring& path) { // only ever given something this transfer made
    std::wstring p = longPath(path); DWORD a = GetFileAttributesW(p.c_str()); if (a == INVALID_FILE_ATTRIBUTES) return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { DeleteFileW(p.c_str()); return; }
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW((p + L"\\*").c_str(), &f);
        if (h != INVALID_HANDLE_VALUE) { do if (wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) removeTree(p + L"\\" + f.cFileName); while (FindNextFileW(h, &f)); FindClose(h); }
    }
    RemoveDirectoryW(p.c_str());
}
std::string macLeaf(const std::string& path) { std::string p = path; while (p.size() > 1 && p.back() == '/') p.pop_back(); return p.substr(p.find_last_of('/') + 1); }
std::wstring windowsName(const std::string& name) {
    std::wstring in = widen(name), n(in.size() * 3 + 16, 0);
    int k = NormalizeString(NormalizationC, in.c_str(), int(in.size()), n.data(), int(n.size())); // the Mac may spell accents as separate marks
    if (k > 0) n.resize(k); else n = in;
    for (auto& c : n) if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
    while (!n.empty() && (n.back() == L'.' || n.back() == L' ')) n.pop_back();
    if (n.empty()) n = L"_";
    std::wstring stem = n.substr(0, n.find(L'.')); while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    static const wchar_t* const taken[] = {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"};
    bool bad = stem.size() == 4 && (!_wcsnicmp(stem.c_str(), L"COM", 3) || !_wcsnicmp(stem.c_str(), L"LPT", 3)) && iswdigit(stem[3]);
    for (auto t : taken) bad |= !_wcsicmp(stem.c_str(), t);
    if (bad) n = L"_" + n;
    if (n.size() > 240) { size_t dot = n.rfind(L'.'); std::wstring ext = dot != std::wstring::npos && n.size() - dot < 20 ? n.substr(dot) : L""; n = n.substr(0, 240 - ext.size()) + ext; }
    return n;
}
Bytes dragOffer(uint32_t token, const std::vector<std::wstring>& paths) {
    Bytes a; auto blob = [&](const std::string& s) { put32(a, uint32_t(s.size())); put(a, s.data(), s.size()); };
    for (auto& p : paths) {
        std::string url = "file:///private/tmp/";
        for (unsigned char c : narrow(leaf(p))) if (isalnum(c) || strchr("-._~", c)) url += char(c); else { char h[4]; snprintf(h, 4, "%%%02X", c); url += h; }
        DWORD at = GetFileAttributesW(longPath(p).c_str()); if (at != INVALID_FILE_ATTRIBUTES && at & FILE_ATTRIBUTE_DIRECTORY) url += '/';
        put32(a, 1); blob("public.file-url"); put32(a, 0); put32(a, 1); blob("com.apple.ostype"); blob("furl"); blob(url);
    }
    Bytes z = zlibPack(a), b = {0x20, 0, 0, 0}; put32(b, token); put32(b, uint32_t(a.size())); put32(b, uint32_t(z.size())); put(b, z.data(), z.size()); return b;
}
std::vector<std::string> dragPaths(const Bytes& b) {
    std::vector<std::string> out; size_t at = 0;
    auto u32 = [&] { if (at + 4 > b.size()) throw Error("short drag"); uint32_t v = rd32(&b[at]); at += 4; return v; };
    auto blob = [&] { uint32_t n = u32(); if (n > b.size() - at) throw Error("short drag"); std::string s(b.begin() + at, b.begin() + at + n); at += n; return s; };
    while (at < b.size()) for (uint32_t f = u32(); f--;) {
        std::string name = blob(); u32(); for (uint32_t t = u32(); t--;) { blob(); blob(); }
        std::string v = blob(); if (name != "public.file-url" || v.compare(0, 7, "file://")) continue;
        size_t s = v.find('/', 7); if (s == std::string::npos) continue;
        std::string p; for (size_t i = s; i < v.size(); i++) { unsigned x; if (v[i] == '%' && i + 2 < v.size() && isxdigit(uint8_t(v[i + 1])) && isxdigit(uint8_t(v[i + 2])) && sscanf(&v[i + 1], "%2x", &x) == 1) { p += char(x); i += 2; } else p += v[i]; }
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (p.size() > 1 && p.size() < 4096 && p.find('\0') == std::string::npos) out.push_back(p);
    }
    return out;
}

FileTransfers::FileTransfers(Send s, std::function<void(const TransferStatus&)> r) : send_(std::move(s)), report_(std::move(r)) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t); id_ = uint32_t(t.QuadPart) & 0xffffff; // not the ids of an earlier session
    thread_ = std::thread([this] { loop(); });
}
FileTransfers::~FileTransfers() { stop(); thread_.join(); }
void FileTransfers::stop() { { std::lock_guard<std::mutex> l(m_); quit_ = cancel_ = true; for (auto& j : jobs_) if (j.down) j.down->done = true; jobs_.clear(); } cv_.notify_all(); room_.notify_all(); }
void FileTransfers::cancel() { { std::lock_guard<std::mutex> l(m_); if (!busy_) return; cancel_ = true; for (auto& j : jobs_) if (j.down) j.down->done = true; jobs_.clear(); } cv_.notify_all(); room_.notify_all(); }
void FileTransfers::upload(std::string folder, std::vector<std::wstring> paths) {
    { std::lock_guard<std::mutex> l(m_); if (quit_) return; jobs_.push_back({std::move(folder), std::move(paths), nullptr}); } cv_.notify_all();
}
std::shared_ptr<DownloadJob> FileTransfers::download(std::vector<std::string> from, std::vector<std::wstring> to) {
    auto d = std::make_shared<DownloadJob>(); d->from = std::move(from); d->to = std::move(to);
    { std::lock_guard<std::mutex> l(m_); if (quit_) { d->done = true; return d; } jobs_.push_back({{}, {}, d}); } cv_.notify_all(); return d;
}
void FileTransfers::receive(Bytes b) {
    if (b.size() < 8) return;
    std::unique_lock<std::mutex> l(m_); uint32_t id = rd32(&b[4]);
    room_.wait(l, [&] { return quit_ || !open_ || id != id_ || inboxBytes_ < kInboxLimit; });
    if (quit_ || !open_ || id != id_) return; // the tail of a stopped copy
    inboxBytes_ += b.size(); inbox_.push_back(std::move(b)); cv_.notify_all();
}
void FileTransfers::begin() { std::lock_guard<std::mutex> l(m_); inbox_.clear(); inboxBytes_ = 0; id_++; open_ = true; }
void FileTransfers::put(Bytes b) { if (!send_(std::move(b))) throw Error("the connection to the Mac was lost"); }
bool FileTransfers::next(Bytes& m, double wait) { // false when nothing came in time
    std::unique_lock<std::mutex> l(m_);
    cv_.wait_for(l, std::chrono::duration<double>(wait), [&] { return cancel_ || !inbox_.empty(); });
    if (cancel_) throw Cancelled{};
    if (inbox_.empty()) return false;
    m = std::move(inbox_.front()); inbox_.pop_front(); inboxBytes_ -= m.size(); room_.notify_all(); return true;
}
void FileTransfers::progress(const std::wstring& verb, const std::wstring& name, uint64_t at, uint64_t total) {
    double t = now(); if (t - said_ < 0.1) return; said_ = t;
    TransferStatus s; s.active = true; s.text = verb + L" " + name; if (items_ > 1) s.text += L" (" + std::to_wstring(item_ + 1) + L" of " + std::to_wstring(items_) + L")";
    if (total) s.text += L"\r\n" + size(at) + L" of " + size(total);
    s.fraction = (item_ + (total ? std::min(1.0, double(at) / total) : 0)) / std::max<size_t>(1, items_); report_(s);
}
void FileTransfers::loop() {
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(m_); cv_.wait(l, [&] { return quit_ || !jobs_.empty(); }); if (quit_) return;
            j = std::move(jobs_.front()); jobs_.pop_front(); cancel_ = false; busy_ = true;
        }
        size_t n = j.down ? j.down->from.size() : j.paths.size(), good = 0; items_ = n; skipped_ = 0; said_ = 0; std::wstring trouble; bool stopped = false; double t0 = now();
        for (item_ = 0; item_ < n && !stopped; item_++) {
            std::wstring why, name = j.down ? widen(macLeaf(j.down->from[item_])) : leaf(j.paths[item_]);
            begin(); bool ok = false, begun = false;
            try {
                progress(j.down ? L"Copying from the Mac:" : L"Copying to the Mac:", name, 0, 0); begun = true;
                ok = j.down ? downloadOne(j.down->from[item_], j.down->to[item_], why) : uploadOne(j.folder, j.paths[item_], why);
            } catch (Cancelled&) { stopped = true; } catch (std::exception& e) { why = widen(e.what()); }
            if (!ok && begun && !quit_) { // a finished or failed copy ignores this; a running one ends
                send_(message(id_, Stop));
                if (stopped && !j.down) Sleep(50);
            }
            { std::lock_guard<std::mutex> l(m_); open_ = false; inbox_.clear(); inboxBytes_ = 0; } room_.notify_all();
            if (ok) { good++; if (j.down) j.down->got.push_back(j.down->to[item_]); }
            else { if (j.down) removeTree(j.down->to[item_]); if (!stopped && trouble.empty()) trouble = L"Could not copy " + name + L": " + why + L"."; }
        }
        TransferStatus s; s.failed = good < n; s.fraction = s.failed ? 0 : 1;
        if (stopped) s.text = j.down ? L"Copy stopped." : L"Copy stopped. The Mac may have kept an unfinished file.";
        else if (!trouble.empty()) s.text = trouble + (good ? L" " + std::to_wstring(good) + L" of " + std::to_wstring(n) + L" copied." : L"");
        else {
            s.text = n == 1 ? L"Copied " + (j.down ? leaf(j.down->to[0]) : leaf(j.paths[0])) : L"Copied " + std::to_wstring(n) + L" items";
            s.text += j.down ? L" from the Mac." : L" to " + widen(macLeaf(j.folder)) + L" on the Mac.";
        }
        if (skipped_) s.text += L" " + std::to_wstring(skipped_) + (skipped_ == 1 ? L" link was" : L" links were") + L" left out.";
        logf("files: %s, %zu of %zu item(s) in %.1f s%s", j.down ? "from the Mac" : "to the Mac", good, n, now() - t0, stopped ? ", stopped" : "");
        bool more; { std::lock_guard<std::mutex> l(m_); more = !jobs_.empty(); busy_ = more; }
        if (j.down) j.down->done = true;
        if (!quit_) report_(s);
    }
}

bool FileTransfers::uploadOne(const std::string& folder, const std::wstring& path, std::wstring& why) {
    std::vector<Entry> all; scan(path, 0, all, skipped_, cancel_);
    if (all.empty()) { why = L"it is a link"; return false; }
    uint64_t total = 0, disk = 0, files = 0, sent = 0; for (auto& e : all) { total += e.size; disk += (e.size + 4095) & ~4095ull; files += !e.dir; }
    auto answered = [&](double wait, bool& ok) { // the Mac's verdict, which can come early when it cannot write there
        Bytes m;
        while (next(m, wait)) if (rd16(&m[2]) == Received && m.size() >= 10) {
            int e = rd16(&m[8]); ok = !e; if (e) why = e == 5 ? L"the Mac does not allow writing in that folder" : L"the Mac could not save it (error " + std::to_wstring(e) + L")"; return true;
        }
        return false;
    };
    bool ok = false; std::wstring top = all[0].name;
    put(message(id_, Destination, pathFields(0, folder)));
    Bytes f; put32(f, all.size() == 1 && !all[0].dir); put32(f, 0); put64(f, total); put64(f, disk); put64(f, files); put64(f, 0); put64(f, all.size() - files); put32(f, 0);
    put(message(id_, Summary, f));
    Bytes buf(kPiece);
    for (auto& e : all) {
        File in; if (!e.dir) { in.h = CreateFileW(longPath(e.path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr); if (!in) { why = e.name + L" could not be opened"; return false; } }
        std::string name = narrow(e.name); Bytes b; put8(b, e.dir ? 2 : 1); b.resize(34 + 8); put64(b, e.size);
        for (const FILETIME* t : {&e.made, &e.changed, &e.changed, &e.read}) putDate(b, *t); put64(b, 0);
        put16(b, e.dir ? 0x10 : 0); put16(b, e.depth); put16(b, e.dir ? 0x41ed : 0x81a4); put32(b, 0x7e); put16(b, uint32_t(name.size())); put16(b, 0); ::put(b, name.data(), name.size()); put8(b, 0);
        put(message(id_, Item, b));
        for (uint64_t left = e.size; left;) {
            if (answered(0, ok)) { if (ok) why = L"the Mac stopped early"; return false; }
            DWORD got = 0; if (!ReadFile(in.h, buf.data(), DWORD(std::min<uint64_t>(left, kPiece)), &got, nullptr) || !got) { why = e.name + L" changed or could not be read"; return false; }
            Bytes d; d.reserve(got + 4); put32(d, got); ::put(d, buf.data(), got); put(message(id_, Data, d));
            left -= got; sent += got; progress(L"Copying to the Mac:", top, sent, total);
        }
    }
    put(message(id_, End, Bytes(4)));
    if (!answered(120, ok)) { why = L"the Mac did not confirm it"; return false; }
    return ok;
}

bool FileTransfers::downloadOne(const std::string& from, const std::wstring& to, std::wstring& why) {
    put(message(id_, Fetch, pathFields(1, from)));
    std::vector<std::wstring> folders; std::vector<std::pair<std::wstring, FILETIME>> stamps; // folder dates go on last: filling a folder changes them
    std::map<std::wstring, int> used; std::wstring shown = widen(macLeaf(from)); File out; FILETIME made{}, changed{};
    uint64_t left = 0, fork = 0, got = 0, total = 0; bool top = false, dated = false; Bytes window; bool packedYet = false;
    auto finish = [&] { if (out) { if (dated) SetFileTime(out.h, &made, nullptr, &changed); out.close(); } };
    auto data = [&](const uint8_t* p, size_t n) {
        size_t k = size_t(std::min<uint64_t>(n, left)); DWORD w;
        if (k && (!out || !WriteFile(out.h, p, DWORD(k), &w, nullptr) || w != k)) throw Error(GetLastError() == ERROR_DISK_FULL ? "this PC's disk is full" : "it could not be written on this PC");
        left -= k; if (n - k > fork) throw Error("the Mac sent more than it announced"); fork -= n - k; got += n; // the resource fork has no place on Windows
        if (!left && !fork) finish();
        progress(L"Copying from the Mac:", shown, got, total);
    };
    for (Bytes m;;) {
        if (!next(m, 60)) { why = L"the Mac stopped answering"; return false; }
        if (rd16(&m[0]) != 1) throw Error("the Mac sent something this app cannot read");
        int cmd = rd16(&m[2]); const uint8_t* p = &m[0] + 8; size_t n = m.size() - 8;
        if (cmd == Summary && n >= 52) {
            total = rd64(p + 8); ULARGE_INTEGER room; std::wstring dir = to.substr(0, to.find_last_of(L'\\'));
            if (GetDiskFreeSpaceExW(dir.c_str(), &room, nullptr, nullptr) && room.QuadPart < total) { why = L"this PC does not have " + size(total) + L" free"; return false; }
        } else if (cmd == Item) {
            if (left || fork) throw Error("a file from the Mac was cut short");
            finish(); if (n < 104) throw Error("the Mac sent something this app cannot read");
            int kind = p[0], depth = rd16(p + 92); uint64_t rsrc = rd64(p + 34), len = rd64(p + 42); size_t nl = rd16(p + 100); // offsets follow the captured messages
            if (104 + nl > n) throw Error("the Mac sent something this app cannot read");
            if (depth ? !top || depth > int(folders.size()) : top) throw Error("the Mac sent a folder this app cannot follow");
            if (kind == 3) { skipped_++; top = true; continue; }
            if (kind != 1 && kind != 2) throw Error("the Mac sent an unknown kind of file");
            folders.resize(depth); std::wstring path = to;
            if (depth) { // names that differ only in ways Windows ignores get a number
                std::wstring w = windowsName(std::string(p + 104, p + 104 + nl)); path = folders.back() + L"\\" + w;
                auto key = [](std::wstring s) { CharLowerBuffW(s.data(), DWORD(s.size())); return s; };
                size_t dot = kind == 1 ? w.rfind(L'.') : std::wstring::npos; if (!dot) dot = std::wstring::npos;
                for (int i = 2; used[key(path)]++; i++) path = folders.back() + L"\\" + w.substr(0, dot) + L" " + std::to_wstring(i) + (dot == std::wstring::npos ? L"" : w.substr(dot));
            }
            top = true; dated = getDate(p + 58, changed); if (!getDate(p + 50, made)) made = changed;
            if (kind == 2) { if (!CreateDirectoryW(longPath(path).c_str(), nullptr)) throw Error("a folder could not be made on this PC"); folders.push_back(path); if (dated) stamps.push_back({path, changed}); continue; }
            out.h = CreateFileW(longPath(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (!out) throw Error("a file could not be made on this PC");
            left = len; fork = rsrc; if (!left && !fork) finish();
        } else if (cmd == Data && n >= 4) {
            if (rd32(p) > n - 4) throw Error("the Mac sent something this app cannot read");
            data(p + 4, rd32(p));
        } else if (cmd == Packed && n >= 10) {
            uint32_t raw = rd32(p + 2), k = rd32(p + 6); if (rd16(p) != 1 || k > n - 10 || raw > 16u << 20) throw Error("the Mac sent something this app cannot read");
            Bytes d = zlibInflateNext(p + 10, k, raw, window, !packedYet); packedYet = true; if (d.size() != raw) throw Error("the Mac sent damaged data"); data(d.data(), d.size());
        } else if (cmd == End) {
            int e = n >= 4 ? int(uint32_t(p[0]) | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24) : 0; // the one little-endian number
            if (e) { why = e == -43 ? L"it is no longer there" : e == -5000 || e == -54 ? L"your Mac user may not read it" : L"the Mac could not read it (error " + std::to_wstring(e) + L")"; return false; }
            if (left || fork) throw Error("a file from the Mac was cut short");
            finish(); if (!top) { why = L"the Mac sent nothing"; return false; }
            DWORD a = GetFileAttributesW(longPath(to).c_str()); if (a == INVALID_FILE_ATTRIBUTES) { why = L"it is a link"; return false; }
            for (auto it = stamps.rbegin(); it != stamps.rend(); ++it) { File d; d.h = CreateFileW(longPath(it->first).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr); if (d) SetFileTime(d.h, nullptr, nullptr, &it->second); }
            return true;
        }
    }
}
