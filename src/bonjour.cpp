#include <winsock2.h>
#include <ws2tcpip.h>
#include "bonjour.h"
#include <windns.h>
#include <mutex>
#include <set>
#include <vector>

namespace {
// Windows may still call back after a cancel, so this is never freed. It is small, and made only when an address fails.
struct Search {
    std::mutex m; std::set<std::wstring> seen; std::vector<std::wstring> fresh; std::string found; uint8_t want[4] = {};
};
void WINAPI onName(DWORD, void* c, PDNS_RECORDW r) {
    auto& s = *static_cast<Search*>(c);
    { std::lock_guard<std::mutex> l(s.m); for (auto* p = r; p; p = p->pNext) if (p->wType == DNS_TYPE_PTR && p->Data.PTR.pNameHost && s.seen.insert(p->Data.PTR.pNameHost).second) s.fresh.push_back(p->Data.PTR.pNameHost); }
    if (r) DnsRecordListFree(r, DnsFreeRecordList);
}
void WINAPI onDetails(DWORD, void* c, PDNS_SERVICE_INSTANCE i) {
    if (!i) return;
    auto& s = *static_cast<Search*>(c);
    if (i->ip4Address && i->pszHostName && !memcmp(i->ip4Address, s.want, 4)) { std::lock_guard<std::mutex> l(s.m); s.found = narrow(i->pszHostName); }
    DnsServiceFreeInstance(i);
}
}

std::string findMacByAddress(const std::string& ipv4, const std::atomic<bool>& quit, double seconds) {
    in_addr a; if (inet_pton(AF_INET, ipv4.c_str(), &a) != 1) return {};
    auto& s = *new Search; memcpy(s.want, &a, 4);
    static wchar_t service[] = L"_rfb._tcp.local";
    auto* cancel = new DNS_SERVICE_CANCEL{};
    DNS_SERVICE_BROWSE_REQUEST q{}; q.Version = DNS_QUERY_REQUEST_VERSION1; q.QueryName = service; q.pBrowseCallback = onName; q.pQueryContext = &s;
    if (DnsServiceBrowse(&q, cancel) != DNS_REQUEST_PENDING) { logf("looking for the Mac by name is not possible here"); return {}; }
    std::vector<std::pair<std::wstring, double>> asked; std::string found; double end = now() + seconds;
    while (!quit && now() < end && found.empty()) {
        std::vector<std::wstring> ask;
        { std::lock_guard<std::mutex> l(s.m); found = s.found; for (auto& n : s.fresh) asked.push_back({n, 0}); s.fresh.clear(); }
        for (auto& [name, at] : asked) if (now() - at > 1) { // an answer is sometimes lost, so ask again
            at = now(); auto* n = new std::wstring(name); auto* k = new DNS_SERVICE_CANCEL{};
            DNS_SERVICE_RESOLVE_REQUEST r{}; r.Version = DNS_QUERY_REQUEST_VERSION1; r.QueryName = n->data(); r.pResolveCompletionCallback = onDetails; r.pQueryContext = &s;
            DnsServiceResolve(&r, k);
        }
        Sleep(20);
    }
    DnsServiceBrowseCancel(cancel);
    while (!found.empty() && found.back() == '.') found.pop_back();
    logf("looked for the Mac by name: %s", found.empty() ? "not found" : found.c_str());
    return found;
}
