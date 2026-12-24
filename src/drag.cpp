#include "drag.h"
#include <shlobj.h>
#include <shellapi.h>

namespace {
template <class I> struct Counted : I {
    LONG refs = 1; virtual ~Counted() {}
    STDMETHODIMP QueryInterface(REFIID id, void** p) override { if (id == IID_IUnknown || id == __uuidof(I)) { *p = static_cast<I*>(this); AddRef(); return S_OK; } *p = nullptr; return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release() override { LONG n = InterlockedDecrement(&refs); if (!n) delete this; return n; }
};
FORMATETC hdropFormat() { return {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }

struct Target : Counted<IDropTarget> {
    DropEvents ev; bool taking = false;
    explicit Target(DropEvents e) : ev(std::move(e)) {}
    STDMETHODIMP DragEnter(IDataObject* d, DWORD, POINTL at, DWORD* effect) override {
        std::vector<std::wstring> paths; FORMATETC f = hdropFormat(); STGMEDIUM m{}; bool copy = *effect & DROPEFFECT_COPY;
        if (copy && SUCCEEDED(d->GetData(&f, &m))) {
            HDROP h = HDROP(m.hGlobal); UINT n = DragQueryFileW(h, UINT(-1), nullptr, 0);
            for (UINT i = 0; i < n; i++) { std::wstring s(DragQueryFileW(h, i, nullptr, 0) + 1, 0); s.resize(DragQueryFileW(h, i, s.data(), UINT(s.size()))); if (!s.empty() && s.back() != L'\\') paths.push_back(s); } // a whole drive has no name to give
            ReleaseStgMedium(&m);
        }
        taking = !paths.empty() && ev.enter(paths); if (taking) ev.over(at);
        *effect = taking ? DROPEFFECT_COPY : DROPEFFECT_NONE; return S_OK;
    }
    STDMETHODIMP DragOver(DWORD, POINTL at, DWORD* effect) override { if (taking) ev.over(at); *effect = taking ? DROPEFFECT_COPY : DROPEFFECT_NONE; return S_OK; }
    STDMETHODIMP DragLeave() override { if (taking) ev.leave(); taking = false; return S_OK; }
    STDMETHODIMP Drop(IDataObject*, DWORD, POINTL at, DWORD* effect) override { if (taking) ev.drop(at); *effect = taking ? DROPEFFECT_COPY : DROPEFFECT_NONE; taking = false; return S_OK; }
};

HGLOBAL hdrop(const std::vector<std::wstring>& paths) {
    size_t n = 1; for (auto& p : paths) n += p.size() + 1;
    HGLOBAL g = GlobalAlloc(GHND, sizeof(DROPFILES) + n * 2); if (!g) return nullptr;
    auto d = static_cast<DROPFILES*>(GlobalLock(g)); d->pFiles = sizeof(DROPFILES); d->fWide = TRUE;
    auto w = reinterpret_cast<wchar_t*>(d + 1); for (auto& p : paths) { memcpy(w, p.c_str(), (p.size() + 1) * 2); w += p.size() + 1; }
    GlobalUnlock(g); return g;
}
bool setPaths(IDataObject* d, const std::vector<std::wstring>& paths) {
    FORMATETC f = hdropFormat(); STGMEDIUM m{}; m.tymed = TYMED_HGLOBAL; m.hGlobal = hdrop(paths);
    if (m.hGlobal && SUCCEEDED(d->SetData(&f, &m, TRUE))) return true;
    if (m.hGlobal) GlobalFree(m.hGlobal); return false;
}
struct Source : Counted<IDropSource> {
    IDataObject* data; size_t count; std::function<std::vector<std::wstring>()> fetch; DWORD effect = 0; bool asked = false;
    STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape || keys & MK_RBUTTON) return DRAGDROP_S_CANCEL;
        if (keys & MK_LBUTTON) return S_OK;
        if (asked || !effect) return DRAGDROP_S_CANCEL; // nothing there takes files
        asked = true; auto got = fetch();
        if (got.empty() || (got.size() != count && !setPaths(data, got))) return DRAGDROP_S_CANCEL;
        return DRAGDROP_S_DROP;
    }
    STDMETHODIMP GiveFeedback(DWORD e) override { effect = e & ~DWORD(DROPEFFECT_SCROLL); return DRAGDROP_S_USEDEFAULTCURSORS; }
};
}

void acceptDrops(HWND h, DropEvents ev) { auto t = new Target(std::move(ev)); RegisterDragDrop(h, t); t->Release(); }
bool dragOut(HWND h, const std::vector<std::wstring>& paths, std::function<std::vector<std::wstring>()> fetch) {
    IDataObject* d = nullptr; if (FAILED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&d)))) return false;
    HRESULT r = E_FAIL;
    if (setPaths(d, paths)) {
        auto s = new Source; s->data = d; s->count = paths.size(); s->fetch = std::move(fetch);
        DWORD effect = 0; r = SHDoDragDrop(h, d, s, DROPEFFECT_COPY, &effect); s->Release();
    }
    d->Release(); return r == DRAGDROP_S_DROP;
}
