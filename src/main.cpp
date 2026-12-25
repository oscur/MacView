#include "session.h"
#include "drag.h"
#include "ui.h"
#include <commctrl.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <wincred.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <algorithm>

namespace {
enum { IDC_HOST = 100, IDC_USER, IDC_PASS, IDC_REMEMBER, IDC_DISPLAY, IDC_FULL, IDC_SWAP, IDC_CONNECT, IDC_STATUS, IDC_LIST, IDC_NAME, IDC_SAVE, IDC_CANCELCOPY, IDC_ADD, IDC_BACK, IDC_UNDO, IDC_TITLE, IDC_HINT, IDC_LOG };
enum { WM_SESSION_STATUS = WM_APP + 1, WM_SESSION_FAILED, WM_SESSION_PICTURE, WM_SESSION_CURSOR, WM_SESSION_CLIP, WM_SESSION_NAME, WM_SESSION_DRAG, WM_SESSION_FOLDER, WM_DEVICE_LOST = WM_APP + 9, WM_SESSION_COPY, WM_DRAG_OUT, WM_SESSION_MOVED };
enum { SC_MV_FULL = 0x1010, SC_MV_MUTE = 0x1020, SC_MV_SWAP = 0x1030 };

HINSTANCE inst; HWND form, viewer, panel, panelButton, bar; TransferStatus panelShows; HFONT font, smallFont, titleFont, boldFont, glyphFont, bigGlyphFont; HHOOK hook; UINT dpi = 96;
std::unique_ptr<Renderer> renderer; std::unique_ptr<AudioOut> audioOut; std::unique_ptr<Session> session;
std::wstring movedTo; // the name that reached the Mac when its address did not
std::wstring hostName, hostTitle, macName, savePw, editing; bool wantSave = false; bool full = false, wantFull = false, swapKeys = false, shown = false, fullHinted = false;
WINDOWPLACEMENT windowed{sizeof(WINDOWPLACEMENT)};
HCURSOR macCursor; DWORD clipSeq = 0; int clipTries = 0;
std::map<uint32_t, uint32_t> held; // scancode -> keysym sent
int buttons = 0, clicks = 0; DWORD clickAt = 0; POINT clickPos{}; int clickButton = 0; double wheelX = 0, wheelY = 0;
struct Saved { std::wstring host, name; }; std::vector<Saved> saved; int hot = -1; // the one-click Macs
struct Removed { std::wstring host, name, user, size, full, swap, pw; } removed; // until Undo is no longer offered
enum Page { Home, Edit } page = Home; bool warn = false; int sizeChoice = 0; std::wstring progressText; // what the window shows
// Files dragged into the Mac: offered as the drag enters, sent once the Mac says which folder it ended on.
std::vector<std::wstring> dragFiles; uint32_t dragToken = 0; POINT dragAt{}; bool dragLive = false; std::map<uint32_t, std::vector<std::wstring>> dropped;
// Files dragged out of it.
std::vector<std::string> macFiles; bool draggingOut = false; double panelUntil = 0; bool copying = false;

struct SizeChoice { const wchar_t* name; int pw, ph, sw, sh; };
const SizeChoice kSizes[] = {{L"Match this PC's screen", 0, 0, 0, 0}, {L"1920 x 1080", 1920, 1080, 1920, 1080}, {L"2560 x 1440", 2560, 1440, 2560, 1440},
    {L"3840 x 2160 (small text)", 3840, 2160, 3840, 2160}, {L"1920 x 1080 Retina (sharpest text)", 3840, 2160, 1920, 1080}, {L"1440 x 900 Retina", 2880, 1800, 1440, 900}};

int S(int v) { return MulDiv(v, dpi, 96); }
std::wstring ini() { return dataDir() + L"\\macs.ini"; }
std::wstring setting(const wchar_t* sec, const wchar_t* key, const wchar_t* def = L"") {
    wchar_t b[512]; GetPrivateProfileStringW(sec, key, def, b, 512, ini().c_str()); return b;
}
std::wstring textOf(HWND h) { std::wstring s(GetWindowTextLengthW(h) + 1, 0); s.resize(GetWindowTextW(h, s.data(), int(s.size()))); return s; }
std::wstring trim(std::wstring s) { while (!s.empty() && iswspace(s.back())) s.pop_back(); size_t i = 0; while (i < s.size() && iswspace(s[i])) i++; return s.substr(i); }
HWND item(int id) { return GetDlgItem(form, id); }

// Passwords live only in Windows Credential Manager.
std::wstring credName(const std::wstring& host) { return L"MacView:" + host; }
bool loadPassword(const std::wstring& host, std::wstring& pw) {
    PCREDENTIALW c; if (!CredReadW(credName(host).c_str(), CRED_TYPE_GENERIC, 0, &c)) return false;
    pw.assign(reinterpret_cast<wchar_t*>(c->CredentialBlob), c->CredentialBlobSize / 2);
    SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize); CredFree(c); return true;
}
void savePassword(const std::wstring& host, const std::wstring& user, const std::wstring& pw) {
    CREDENTIALW c{}; std::wstring n = credName(host); c.Type = CRED_TYPE_GENERIC; c.TargetName = n.data(); c.UserName = const_cast<wchar_t*>(user.c_str());
    c.CredentialBlob = reinterpret_cast<BYTE*>(const_cast<wchar_t*>(pw.c_str())); c.CredentialBlobSize = DWORD(pw.size() * 2); c.Persist = CRED_PERSIST_LOCAL_MACHINE;
    CredWriteW(&c, 0);
}

// Windows keeps names outside the PC's own code page only if the file is UTF-16.
void unicodeIni() {
    HANDLE h = CreateFileW(ini().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return;
    char b[65536]; DWORD n = 0, w; ReadFile(h, b, sizeof b, &n, nullptr);
    if (n < sizeof b && !(n >= 2 && uint8_t(b[0]) == 0xff && uint8_t(b[1]) == 0xfe)) {
        std::wstring t = L"\xfeff"; int k = n ? MultiByteToWideChar(CP_ACP, 0, b, int(n), nullptr, 0) : 0; t.resize(1 + k); if (k) MultiByteToWideChar(CP_ACP, 0, b, int(n), &t[1], k);
        SetFilePointer(h, 0, nullptr, FILE_BEGIN); WriteFile(h, t.data(), DWORD(t.size() * 2), &w, nullptr); SetEndOfFile(h);
    }
    CloseHandle(h);
}
void store(const std::wstring& sec, const wchar_t* key, const wchar_t* v) { WritePrivateProfileStringW(sec.c_str(), key, v, ini().c_str()); }
bool isSaved(const std::wstring& host) { std::wstring pw; bool k = loadPassword(host, pw); SecureZeroMemory(pw.data(), pw.size() * 2); return k || setting(host.c_str(), L"saved") == L"1"; }
void forget(const std::wstring& host) { CredDeleteW(credName(host).c_str(), CRED_TYPE_GENERIC, 0); store(host, L"saved", nullptr); store(host, L"name", nullptr); }
void saveMac(const std::wstring& host, const std::wstring& name, const std::wstring& user, const std::wstring& pw) { // the options come from the form
    if (!editing.empty() && _wcsicmp(editing.c_str(), host.c_str())) { forget(editing); store(editing, nullptr, nullptr); } // its address was changed
    editing.clear(); store(host, L"saved", L"1"); store(host, L"name", name.c_str()); store(host, L"user", user.c_str());
    store(host, L"size", std::to_wstring(sizeChoice).c_str()); store(host, L"full", Button_GetCheck(item(IDC_FULL)) ? L"1" : L"0"); store(host, L"swap", Button_GetCheck(item(IDC_SWAP)) ? L"1" : L"0");
    if (!pw.empty()) savePassword(host, user, pw);
}

// ------------------------------------------------------------------ main window
// Two pages: the saved Macs, and one Mac's details.
bool keepStats = false; // show and log frame rate and delay; problems are always logged
// The message takes the room its text needs. On the first page it grows upward and the list gives way.
void placeStatus() {
    bool undo = GetWindowLongW(item(IDC_UNDO), GWL_STYLE) & WS_VISIBLE; int w = page == Home && undo ? 300 : 392; std::wstring s = textOf(item(IDC_STATUS));
    RECT r{0, 0, S(w), 0}; HDC dc = GetDC(form); HGDIOBJ old = SelectObject(dc, smallFont); DrawTextW(dc, s.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX); SelectObject(dc, old); ReleaseDC(form, dc);
    if (page == Edit) { MoveWindow(item(IDC_STATUS), S(24), S(542), S(w), S(94), TRUE); return; }
    int h = std::clamp<int>(r.bottom + S(4), S(40), S(200)), y = S(512) - h;
    MoveWindow(item(IDC_STATUS), S(24), y, S(w), h, TRUE); MoveWindow(item(IDC_LIST), S(24), S(72), S(392), y - S(8) - S(72), TRUE); InvalidateRect(form, nullptr, TRUE);
}
void setStatus(const std::wstring& s, bool bad = false) { warn = bad; SetWindowTextW(item(IDC_STATUS), s.c_str()); placeStatus(); InvalidateRect(item(IDC_STATUS), nullptr, TRUE); }
void redrawList() { InvalidateRect(item(IDC_LIST), nullptr, FALSE); }
void endUndo() { KillTimer(form, 1); SecureZeroMemory(removed.pw.data(), removed.pw.size() * 2); removed = {}; ShowWindow(item(IDC_UNDO), SW_HIDE); placeStatus(); }
void setBusy(bool busy) {
    for (int id : {IDC_SAVE, IDC_HOST, IDC_USER, IDC_PASS, IDC_NAME, IDC_REMEMBER, IDC_DISPLAY, IDC_FULL, IDC_SWAP, IDC_BACK}) EnableWindow(item(id), !busy);
    SetWindowTextW(item(IDC_CONNECT), busy ? L"Cancel" : L"Connect"); SetWindowTextW(item(IDC_ADD), busy ? L"Cancel" : L"Add a Mac"); redrawList(); InvalidateRect(form, nullptr, FALSE);
}
void showPage(Page p) {
    page = p; endUndo(); setStatus(L"");
    for (int id : {IDC_LIST, IDC_ADD, IDC_HINT, IDC_LOG}) ShowWindow(item(id), p == Home ? SW_SHOW : SW_HIDE);
    if (p == Home && saved.empty()) ShowWindow(item(IDC_LIST), SW_HIDE);
    for (int id : {IDC_BACK, IDC_HOST, IDC_USER, IDC_PASS, IDC_NAME, IDC_DISPLAY, IDC_REMEMBER, IDC_FULL, IDC_SWAP, IDC_CONNECT, IDC_SAVE}) ShowWindow(item(id), p == Edit ? SW_SHOW : SW_HIDE);
    for (HWND c = GetWindow(form, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) if (GetDlgCtrlID(c) == 0xffff) ShowWindow(c, p == Edit ? SW_SHOW : SW_HIDE); // the field labels
    if (p == Home) { SetWindowTextW(item(IDC_TITLE), L"Your Macs"); SetWindowTextW(item(IDC_PASS), L""); editing.clear(); }
    MoveWindow(item(IDC_TITLE), S(24), S(p == Home ? 22 : 58), S(392), S(36), TRUE); placeStatus();
    InvalidateRect(form, nullptr, TRUE); SetFocus(item(p == Home ? (saved.empty() ? IDC_ADD : IDC_LIST) : IDC_HOST));
}
void fillFrom(const std::wstring& host) {
    auto get = [&](const wchar_t* k, const wchar_t* d = L"") { return setting(host.c_str(), k, d); }; std::wstring pw;
    SetWindowTextW(item(IDC_HOST), host.c_str()); SetWindowTextW(item(IDC_NAME), get(L"name").c_str()); SetWindowTextW(item(IDC_USER), get(L"user").c_str());
    if (!host.empty()) loadPassword(host, pw); SetWindowTextW(item(IDC_PASS), pw.c_str()); SecureZeroMemory(pw.data(), pw.size() * 2);
    Button_SetCheck(item(IDC_REMEMBER), TRUE); sizeChoice = std::clamp(_wtoi(get(L"size", L"0").c_str()), 0, int(std::size(kSizes)) - 1); SetWindowTextW(item(IDC_DISPLAY), kSizes[sizeChoice].name);
    // Macs saved by earlier versions shared one setting for these two.
    Button_SetCheck(item(IDC_FULL), get(L"full", setting(L"*app", L"full").c_str()) == L"1"); Button_SetCheck(item(IDC_SWAP), get(L"swap", setting(L"*app", L"swap").c_str()) == L"1");
}
void editMac(const std::wstring& host, const std::wstring& title) { fillFrom(host); SetWindowTextW(item(IDC_TITLE), title.c_str()); showPage(Edit); editing = host; setStatus(L"While you are connected, the Mac's own screen goes blank and its sound plays on this PC."); }
void loadHosts() {
    wchar_t names[8192] = {}; HWND list = item(IDC_LIST); ListBox_ResetContent(list); saved.clear(); hot = -1;
    GetPrivateProfileSectionNamesW(names, 8192, ini().c_str());
    for (wchar_t* p = names; *p; p += wcslen(p) + 1) if (*p != L'*' && isSaved(p)) { std::wstring n = setting(p, L"name"); saved.push_back({p, n.empty() ? p : n}); }
    std::sort(saved.begin(), saved.end(), [](auto& a, auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    for (auto& m : saved) ListBox_AddString(list, (m.name + L", " + m.host).c_str());
    if (!saved.empty()) ListBox_SetCurSel(list, 0);
}
void endSession(const std::wstring& message, bool bad = false);

void startSession() {
    std::wstring host = trim(textOf(item(IDC_HOST))), user = trim(textOf(item(IDC_USER))), pw = textOf(item(IDC_PASS));
    if (host.empty() || user.empty() || pw.empty()) {
        setStatus(L"Enter the Mac's address, and the user name and password you use on that Mac.", true); SetFocus(item(host.empty() ? IDC_HOST : user.empty() ? IDC_USER : IDC_PASS)); return;
    }
    if (host.find_first_of(L"[]=*\r\n") != std::wstring::npos) { setStatus(L"That address has characters an address cannot have.", true); return; }
    bool remember = Button_GetCheck(item(IDC_REMEMBER)); wantFull = Button_GetCheck(item(IDC_FULL)); swapKeys = Button_GetCheck(item(IDC_SWAP));
    endUndo();
    std::wstring name = trim(textOf(item(IDC_NAME))); macName.clear(); hostTitle = name.empty() ? host : name;
    wantSave = remember; if (remember) savePw = pw; else if (isSaved(host)) { forget(host); store(host, nullptr, nullptr); } // saved once the Mac has accepted it

    SessionConfig cfg; cfg.host = narrow(host);
    if (size_t c = cfg.host.find(':'); c != std::string::npos && c == cfg.host.rfind(':')) { cfg.port = std::clamp(atoi(cfg.host.c_str() + c + 1), 1, 65535); cfg.host.resize(c); }
    cfg.user = narrow(user); cfg.password = narrow(pw); SecureZeroMemory(pw.data(), pw.size() * 2);
    SizeChoice z = kSizes[sizeChoice];
    if (!z.pw) {
        HMONITOR m = MonitorFromWindow(form, MONITOR_DEFAULTTONEAREST); MONITORINFO mi{sizeof mi}; GetMonitorInfoW(m, &mi);
        UINT dx = 96, dy = 96; GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dx, &dy);
        double w = mi.rcMonitor.right - mi.rcMonitor.left, h = mi.rcMonitor.bottom - mi.rcMonitor.top, k = std::min({1.0, 3840 / w, 2160 / h});
        int d = dx >= 144 && w * k >= 1600 && h * k >= 1200 ? 2 : 1; // the Mac takes 1x or 2x only
        z.sw = std::max(800, int(w * k / d) & ~1); z.sh = std::max(600, int(h * k / d) & ~1); z.pw = z.sw * d; z.ph = z.sh * d;
    }
    cfg.pixelW = z.pw; cfg.pixelH = z.ph; cfg.pointW = z.sw; cfg.pointH = z.sh;
    hostName = host; movedTo.clear(); progressText = L"Connecting..."; setBusy(true); shown = false; fullHinted = false;
    try {
        renderer = std::make_unique<Renderer>(viewer); renderer->measure = keepStats; audioOut = std::make_unique<AudioOut>();
        SessionEvents ev;
        auto text = [](UINT msg) { return [msg](const std::string& s) { PostMessageW(viewer, msg, 0, LPARAM(new std::wstring(widen(s)))); }; };
        ev.status = text(WM_SESSION_STATUS); ev.failed = text(WM_SESSION_FAILED); ev.clipboard = text(WM_SESSION_CLIP); ev.macName = text(WM_SESSION_NAME); ev.moved = text(WM_SESSION_MOVED);
        ev.macDrag = [](const std::vector<std::string>& p) { PostMessageW(viewer, WM_SESSION_DRAG, 0, LPARAM(new std::vector<std::string>(p))); };
        ev.dropFolder = [](uint32_t token, const std::string& f) { PostMessageW(viewer, WM_SESSION_FOLDER, token, LPARAM(new std::string(f))); };
        ev.transfer = [](const TransferStatus& t) { PostMessageW(viewer, WM_SESSION_COPY, 0, LPARAM(new TransferStatus(t))); };
        ev.firstPicture = [] { PostMessageW(viewer, WM_SESSION_PICTURE, 0, 0); };
        ev.cursor = [](const CursorShape& s) { PostMessageW(viewer, WM_SESSION_CURSOR, 0, LPARAM(new CursorShape(s))); };
        session = std::make_unique<Session>(std::move(cfg), std::move(ev), *renderer, *audioOut);
    } catch (std::exception& e) { endSession(widen(e.what()), true); }
}

void connectSaved(int i) {
    if (i < 0 || i >= int(saved.size()) || session) return;
    Saved m = saved[i]; editing.clear(); setStatus(L""); fillFrom(m.host);
    if (!GetWindowTextLengthW(item(IDC_USER)) || !GetWindowTextLengthW(item(IDC_PASS))) { editMac(m.host, L"Edit " + m.name); setStatus(L"Type your password for this Mac."); SetFocus(item(IDC_PASS)); return; }
    startSession();
}
void removeMac(const Saved& m) {
    auto get = [&](const wchar_t* k) { return setting(m.host.c_str(), k); }; endUndo();
    removed = {m.host, get(L"name"), get(L"user"), get(L"size"), get(L"full"), get(L"swap"), {}}; loadPassword(m.host, removed.pw);
    forget(m.host); store(m.host, nullptr, nullptr); loadHosts(); auto keep = std::move(removed); removed = {}; showPage(Home); removed = std::move(keep);
    setStatus(L"Removed " + m.name + L"."); ShowWindow(item(IDC_UNDO), SW_SHOW); placeStatus(); SetTimer(form, 1, 12000, nullptr);
}
void undoRemove() {
    if (removed.host.empty()) return; Removed m = removed; const wchar_t* h = m.host.c_str();
    store(h, L"saved", L"1"); store(h, L"name", m.name.c_str()); store(h, L"user", m.user.c_str()); store(h, L"size", m.size.c_str()); store(h, L"full", m.full.c_str()); store(h, L"swap", m.swap.c_str());
    if (!m.pw.empty()) savePassword(m.host, m.user, m.pw); SecureZeroMemory(m.pw.data(), m.pw.size() * 2); loadHosts(); showPage(Home);
}
void savedMenu(int i, POINT at) {
    if (i < 0 || i >= int(saved.size()) || session) return;
    Saved m = saved[i]; HMENU menu = CreatePopupMenu(); AppendMenuW(menu, MF_STRING, 1, L"Connect"); AppendMenuW(menu, MF_STRING, 2, L"Edit"); AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); AppendMenuW(menu, MF_STRING, 3, L"Remove");
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, form, nullptr); DestroyMenu(menu);
    if (cmd == 1) connectSaved(i); else if (cmd == 2) editMac(m.host, L"Edit " + m.name); else if (cmd == 3) removeMac(m);
}
void sizeMenu() {
    HMENU menu = CreatePopupMenu(); RECT r; GetWindowRect(item(IDC_DISPLAY), &r); for (int i = 0; i < int(std::size(kSizes)); i++) AppendMenuW(menu, MF_STRING | (i == sizeChoice ? MF_CHECKED : 0), i + 1, kSizes[i].name);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD, r.left, r.bottom + S(4), 0, form, nullptr); DestroyMenu(menu); if (cmd) { sizeChoice = cmd - 1; SetWindowTextW(item(IDC_DISPLAY), kSizes[sizeChoice].name); }
}
void saveFromForm() {
    std::wstring host = trim(textOf(item(IDC_HOST))), user = trim(textOf(item(IDC_USER))), pw = textOf(item(IDC_PASS));
    if (host.empty() || user.empty()) { setStatus(L"Enter at least the Mac's address and your user name on it.", true); SetFocus(item(host.empty() ? IDC_HOST : IDC_USER)); return; }
    if (host.find_first_of(L"[]=*\r\n") != std::wstring::npos) { setStatus(L"That address has characters an address cannot have.", true); return; }
    saveMac(host, trim(textOf(item(IDC_NAME))), user, pw); SecureZeroMemory(pw.data(), pw.size() * 2);
    loadHosts(); showPage(Home); setStatus(L"Saved.");
}
LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    auto at = [&](LPARAM p) { DWORD r = DWORD(SendMessageW(h, LB_ITEMFROMPOINT, 0, p)); int i = LOWORD(r); return HIWORD(r) || i >= int(saved.size()) ? -1 : i; };
    auto menuAt = [&](int i) { POINT p; GetCursorPos(&p); savedMenu(i, p); };
    switch (m) {
    case WM_MOUSEMOVE: { int i = at(lp); if (i != hot) { hot = i; InvalidateRect(h, nullptr, FALSE); TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h}; TrackMouseEvent(&t); } return 0; }
    case WM_MOUSELEAVE: hot = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, hot >= 0 ? IDC_HAND : IDC_ARROW)); return TRUE;
    case WM_ERASEBKGND: { RECT c; GetClientRect(h, &c); c.top = std::min<int>(c.bottom, int(saved.size() - ListBox_GetTopIndex(h)) * S(76)); FillRect(HDC(wp), &c, ui::backBrush()); return 1; }
    case WM_KEYDOWN: if (wp == VK_DELETE && !session) { int i = ListBox_GetCurSel(h); if (i >= 0 && i < int(saved.size())) removeMac(saved[i]); return 0; } break;
    case WM_LBUTTONDOWN: SetFocus(h); if (int i = at(lp); i >= 0) ListBox_SetCurSel(h, i); return 0;
    case WM_LBUTTONDBLCLK: return 0; // the first click already connected
    case WM_LBUTTONUP: { int i = at(lp); if (i < 0 || i != ListBox_GetCurSel(h)) return 0; RECT c; GetClientRect(h, &c); if (GET_X_LPARAM(lp) > c.right - S(48)) menuAt(i); else connectSaved(i); return 0; }
    case WM_RBUTTONUP: { int i = at(lp); if (i >= 0) { ListBox_SetCurSel(h, i); menuAt(i); } return 0; }
    case WM_CONTEXTMENU: if (lp == -1) { int i = ListBox_GetCurSel(h); RECT r; if (ListBox_GetItemRect(h, i, &r) != LB_ERR) { POINT p{r.left + S(20), r.bottom}; ClientToScreen(h, &p); savedMenu(i, p); } } return 0;
    }
    return DefSubclassProc(h, m, wp, lp);
}
void drawSaved(const DRAWITEMSTRUCT& d) {
    if (d.itemID >= saved.size()) return;
    ui::Canvas c(d.hDC, d.rcItem); RECT r = d.rcItem; r.bottom -= S(8); auto& m = saved[d.itemID];
    bool mine = session && !shown && m.host == hostName, over = int(d.itemID) == hot && !session, focus = d.itemState & ODS_SELECTED && d.itemState & ODS_FOCUS && !(d.itemState & ODS_NOFOCUSRECT);
    ui::box(c.dc, r, S(10), over ? ui::kCardHot : ui::kCard, mine || focus ? ui::kAccent : ui::kNone, float(S(2)));
    RECT t{r.left + S(14), r.top + S(14), r.left + S(54), r.top + S(54)}; ui::box(c.dc, t, S(9), session && !mine ? ui::kLine : ui::kAccent); ui::text(c.dc, ui::kScreen, t, bigGlyphFont, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    RECT a{r.left + S(68), r.top + S(12), r.right - S(52), r.top + S(35)}, b{a.left, a.bottom, a.right, a.bottom + S(21)};
    ui::text(c.dc, m.name, a, boldFont, session && !mine ? ui::kOff : ui::kText); ui::text(c.dc, mine ? progressText : m.name == m.host ? L"Click to connect" : m.host, b, font, mine ? ui::kAccentHot : session ? ui::kOff : ui::kDim);
    if (!session) { RECT e{r.right - S(48), r.top, r.right, r.bottom}; ui::text(c.dc, ui::kMore, e, glyphFont, over ? ui::kText : ui::kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE); }
}
// Every button is a real one, for the keyboard and screen readers; only its looks are ours.
LRESULT drawButton(const NMCUSTOMDRAW& d) {
    if (d.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    int id = int(d.hdr.idFrom); HWND h = d.hdr.hwndFrom; bool over = d.uItemState & CDIS_HOT, down = d.uItemState & CDIS_SELECTED, off = d.uItemState & CDIS_DISABLED, focus = d.uItemState & CDIS_FOCUS && ui::keyboardCues(h);
    ui::Canvas c(d.hdc, d.rc); RECT r = d.rc; std::wstring s = textOf(h); COLORREF ink = off ? ui::kOff : ui::kText; const UINT mid = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
    if (id == IDC_REMEMBER || id == IDC_FULL || id == IDC_SWAP || id == IDC_LOG) {
        bool on = Button_GetCheck(h) == BST_CHECKED; int y = (r.top + r.bottom) / 2; RECT b{r.left, y - S(10), r.left + S(20), y + S(10)}, t{b.right + S(10), r.top, r.right, r.bottom};
        ui::box(c.dc, b, S(5), on ? (off ? ui::kLine : ui::kAccent) : over ? ui::kCardHot : ui::kCard, focus ? ui::kText : on ? ui::kNone : ui::kLine, float(S(focus ? 2 : 1)));
        if (on) ui::text(c.dc, ui::kTick, b, glyphFont, RGB(255, 255, 255), mid); ui::text(c.dc, s, t, font, ink); return CDRF_SKIPDEFAULT;
    }
    if (id == IDC_BACK) { RECT g{r.left, r.top, r.left + S(24), r.bottom}, t{g.right + S(2), r.top, r.right, r.bottom}; if (!over && !off) ink = ui::kDim; ui::text(c.dc, ui::kBackArrow, g, glyphFont, ink, mid); ui::text(c.dc, s, t, font, ink); if (focus) ui::box(c.dc, r, S(6), ui::kNone, ui::kAccent, float(S(2))); return CDRF_SKIPDEFAULT; }
    bool main = (id == IDC_CONNECT || id == IDC_ADD) && !session; COLORREF line = focus ? (main ? ui::kText : ui::kAccent) : main ? ui::kNone : ui::kLine;
    ui::box(c.dc, r, S(8), main ? (down ? ui::kAccent : over ? ui::kAccentHot : ui::kAccent) : down ? ui::kPressed : over ? ui::kCardHot : ui::kCard, line, float(S(focus ? 2 : 1)));
    if (id == IDC_DISPLAY) { RECT t{r.left + S(12), r.top, r.right - S(36), r.bottom}, g{r.right - S(36), r.top, r.right, r.bottom}; ui::text(c.dc, s, t, font, ink); ui::text(c.dc, ui::kDown, g, glyphFont, off ? ui::kOff : ui::kDim, mid); return CDRF_SKIPDEFAULT; }
    ui::text(c.dc, s, r, main ? boldFont : font, main ? RGB(255, 255, 255) : ink, mid); return CDRF_SKIPDEFAULT;
}

// ------------------------------------------------------------------ keyboard
uint32_t keysym(const KBDLLHOOKSTRUCT& k, bool shift, bool command) {
    bool ext = k.flags & LLKHF_EXTENDED;
    switch (k.vkCode) {
    case VK_BACK: return 0xff08; case VK_TAB: return 0xff09; case VK_RETURN: return ext ? 0xff8d : 0xff0d; case VK_ESCAPE: return 0xff1b;
    case VK_DELETE: return ext ? 0xffff : 0xffae; case VK_HOME: return 0xff50; case VK_LEFT: return 0xff51; case VK_UP: return 0xff52; case VK_RIGHT: return 0xff53;
    case VK_DOWN: return 0xff54; case VK_PRIOR: return 0xff55; case VK_NEXT: return 0xff56; case VK_END: return 0xff57;
    case VK_LSHIFT: case VK_SHIFT: return 0xffe1; case VK_RSHIFT: return 0xffe2;
    // The Mac reads Alt keysyms as Command and Meta keysyms as Option.
    case VK_LCONTROL: case VK_CONTROL: return swapKeys ? 0xffe9 : 0xffe3; case VK_RCONTROL: return swapKeys ? 0xffea : 0xffe4;
    case VK_LMENU: case VK_MENU: return swapKeys ? 0xffe7 : 0xffe9; case VK_RMENU: return swapKeys ? 0xffe8 : 0xffea;
    case VK_LWIN: return swapKeys ? 0xffe3 : 0xffe7; case VK_RWIN: return swapKeys ? 0xffe4 : 0xffe8;
    case VK_MULTIPLY: return 0xffaa; case VK_ADD: return 0xffab; case VK_SUBTRACT: return 0xffad; case VK_DECIMAL: return 0xffae; case VK_DIVIDE: return 0xffaf;
    }
    if (k.vkCode >= VK_NUMPAD0 && k.vkCode <= VK_NUMPAD9) return 0xffb0 + k.vkCode - VK_NUMPAD0;
    if (k.vkCode >= VK_F1 && k.vkCode <= VK_F20) return 0xffbe + k.vkCode - VK_F1;
    BYTE st[256] = {}; wchar_t out[8] = {};
    if (shift) st[VK_SHIFT] = 0x80;
    if (!command && (GetKeyState(VK_CAPITAL) & 1)) st[VK_CAPITAL] = 1; // Caps Lock must not turn Command-Z into Command-Shift-Z
    int n = ToUnicodeEx(k.vkCode, k.scanCode, st, out, 8, 4, GetKeyboardLayout(0));
    if (!n || out[0] < 0x20) return 0;
    return out[0] < 0x100 ? out[0] : 0x01000000 | out[0];
}
void releaseKeys() { if (session) for (auto& h : held) session->key(h.second, false); held.clear(); }
void toggleFull();
bool inFront() { HWND f = GetForegroundWindow(); return f && (f == viewer || f == panel || f == bar); } // a click on the copy panel must not cost the keyboard
LRESULT CALLBACK keyHook(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION || !session || !shown || draggingOut || !inFront()) return CallNextHookEx(hook, code, wp, lp);
    auto& k = *reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
    bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN; uint32_t id = k.scanCode | (k.flags & LLKHF_EXTENDED ? 0x10000 : 0);
    if (k.vkCode == VK_CAPITAL || k.vkCode == VK_NUMLOCK) return CallNextHookEx(hook, code, wp, lp); // kept on this side
    auto isHeld = [](std::initializer_list<uint32_t> ids) { for (uint32_t i : ids) if (held.count(i)) return true; return false; };
    bool ctrl = isHeld({0x1d, 0x1001d}), alt = isHeld({0x38, 0x10038}), shift = isHeld({0x2a, 0x36, 0x10036}), win = isHeld({0x1005b, 0x1005c});
    if (down && ctrl && alt) {
        int cmd = k.vkCode == VK_RETURN ? 1 : k.vkCode == 'M' ? 2 : k.vkCode == 'Q' ? 3 : 0;
        if (cmd) {
            releaseKeys();
            if (cmd == 1) PostMessageW(viewer, WM_SYSCOMMAND, SC_MV_FULL, 0); else if (cmd == 2) ShowWindowAsync(viewer, SW_MINIMIZE); else PostMessageW(viewer, WM_CLOSE, 0, 0);
            return 1;
        }
    }
    if (down) {
        auto it = held.find(id); uint32_t sym = it != held.end() ? it->second : keysym(k, shift, ctrl || alt || win);
        if (sym) { held[id] = sym; session->key(sym, true); }
    } else if (auto it = held.find(id); it != held.end()) { session->key(it->second, false); held.erase(it); }
    else return CallNextHookEx(hook, code, wp, lp); // it went down before we had the keyboard
    return 1;
}

// ------------------------------------------------------------------ viewer
// In full screen nothing of ours is on screen. Resting the pointer on the middle of the very top edge brings up this bar.
// It stays clear of the corners, where the Mac keeps its menus, and goes away with the pointer.
struct BarButton { const wchar_t *glyph, *label; UINT cmd; };
const BarButton kBar[] = {{L"\xe767", L"Mute the Mac", SC_MV_MUTE}, {L"\xe921", L"Minimize   Ctrl+Alt+M", SC_MINIMIZE}, {L"\xe923", L"Exit full screen   Ctrl+Alt+Enter", SC_MV_FULL}, {L"\xe8bb", L"Disconnect   Ctrl+Alt+Q", SC_CLOSE}};
const int kBarButtons = int(std::size(kBar)); int barHot = -1, barDown = -1, barAlpha = 0; bool barWanted = false, barHint = false; double barTopSince = 0, barUntil = 0;
RECT barButton(int i) { int x = S(430 - 6 - 44 * (kBarButtons - i)); return {x, S(5), x + S(44), S(41)}; }
int barAt(POINT p) { for (int i = 0; i < kBarButtons; i++) { RECT r = barButton(i); if (PtInRect(&r, p)) return i; } return -1; }
void hideBar() { barWanted = false; barAlpha = 0; barTopSince = 0; barHot = barDown = -1; barHint = false; ShowWindow(bar, SW_HIDE); }
void callBar(double seconds) { barWanted = true; barUntil = now() + seconds; }
void barTick() { // 30 times a second in full screen
    if (!full || !shown || IsIconic(viewer) || !inFront()) { if (barAlpha || barWanted) hideBar(); return; }
    POINT p; GetCursorPos(&p); RECT v; GetWindowRect(viewer, &v); int w = S(430), h = S(46), x = (v.left + v.right - w) / 2; double t = now();
    bool busy = buttons || dragLive || draggingOut; // someone dragging things about on the Mac
    if (!busy && p.y < v.top + 2 && p.x >= v.left + (v.right - v.left) / 3 && p.x < v.right - (v.right - v.left) / 3) { if (!barTopSince) barTopSince = t; if (t - barTopSince > 0.25) callBar(0.5); } else barTopSince = 0;
    if (barAlpha && !busy && p.x >= x - S(12) && p.x < x + w + S(12) && p.y >= v.top && p.y < v.top + S(8) + h + S(12)) { callBar(0.5); if (barHint) { barHint = false; InvalidateRect(bar, nullptr, FALSE); } }
    if (busy || t > barUntil) barWanted = false;
    int a = std::clamp(barAlpha + (barWanted ? 60 : -40), 0, 250); if (a == barAlpha) return;
    if (!barAlpha) { barHot = barDown = -1; SetWindowPos(bar, HWND_TOP, x, v.top + S(8), w, h, SWP_NOACTIVATE); }
    if (!a) barHint = false; barAlpha = a; SetLayeredWindowAttributes(bar, 0, BYTE(a), LWA_ALPHA); ShowWindow(bar, a ? SW_SHOWNOACTIVATE : SW_HIDE);
}
LRESULT CALLBACK barProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    auto hover = [&](int i) { if (i != barHot) { barHot = i; InvalidateRect(h, nullptr, FALSE); } };
    switch (m) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE; // the keyboard stays with the Mac
    case WM_MOUSEMOVE: { hover(barAt(p)); TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0}; TrackMouseEvent(&t); return 0; }
    case WM_MOUSELEAVE: barDown = -1; hover(-1); return 0;
    case WM_LBUTTONDOWN: barDown = barAt(p); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: {
        int i = barAt(p); bool click = i >= 0 && i == barDown; barDown = -1; InvalidateRect(h, nullptr, FALSE); if (!click) return 0;
        UINT c = kBar[i].cmd; if (c != SC_MV_MUTE) hideBar(); if (c == SC_CLOSE) PostMessageW(viewer, WM_CLOSE, 0, 0); else PostMessageW(viewer, WM_SYSCOMMAND, c, 0); return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        { ui::Canvas c(dc, r); bool muted = audioOut && audioOut->muted; RECT t{S(16), 0, barButton(0).left - S(8), r.bottom};
          ui::text(c.dc, barHot < 0 ? (barHint ? L"Point up here to get this bar" : hostTitle) : barHot == 0 && muted ? L"Unmute the Mac" : kBar[barHot].label, t, barHot < 0 ? boldFont : font, barHot < 0 ? ui::kText : ui::kDim);
          for (int i = 0; i < kBarButtons; i++) { RECT b = barButton(i); bool on = i == barHot, off = kBar[i].cmd == SC_CLOSE;
              if (on) ui::box(c.dc, b, S(6), off ? RGB(196, 43, 28) : i == barDown ? ui::kPressed : ui::kCardHot);
              ui::text(c.dc, i == 0 && muted ? L"\xe74f" : kBar[i].glyph, b, glyphFont, on ? RGB(255, 255, 255) : ui::kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE); } }
        EndPaint(h, &ps); return 0;
    }
    case WM_CLOSE: return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
void buildBar() {
    bar = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"MacViewBar", L"MacView full screen bar", WS_POPUP, 0, 0, 10, 10, viewer, nullptr, inst, nullptr);
    int round = 2; DwmSetWindowAttribute(bar, 33, &round, sizeof round); COLORREF edge = ui::kLine; DwmSetWindowAttribute(bar, 34, &edge, sizeof edge);
}
void coverScreen() {
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(viewer, MONITOR_DEFAULTTONEAREST), &mi); RECT r = mi.rcMonitor;
    SetWindowPos(viewer, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
}
void toggleFull() {
    DWORD st = GetWindowLongW(viewer, GWL_STYLE); full = !full;
    int corner = full ? 1 : 0; DwmSetWindowAttribute(viewer, 33, &corner, sizeof corner); COLORREF edge = full ? 0xfffffffe : 0xffffffff; DwmSetWindowAttribute(viewer, 34, &edge, sizeof edge); // no rounding, no outline
    if (full) {
        GetWindowPlacement(viewer, &windowed); SetWindowLongW(viewer, GWL_STYLE, st & ~WS_OVERLAPPEDWINDOW); coverScreen();
        RegisterHotKey(viewer, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_RETURN); // the way out even if Windows has dropped our keyboard hook; the hook, when it is there, comes first
        SetTimer(viewer, 5, 33, nullptr); if (!fullHinted) { fullHinted = true; barHint = true; callBar(5); } // once per session, so it is known to exist
            logf("full screen: on");
    } else {
        logf("full screen: off"); KillTimer(viewer, 5); UnregisterHotKey(viewer, 1); hideBar(); if (!IsWindowVisible(viewer)) windowed.showCmd = SW_HIDE;
        SetWindowLongW(viewer, GWL_STYLE, st | WS_OVERLAPPEDWINDOW); SetWindowPlacement(viewer, &windowed);
        SetWindowPos(viewer, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    }
}
// ------------------------------------------------------------------ files
void placePanel() {
    RECT c; GetClientRect(viewer, &c); POINT p{c.right / 2, c.bottom}; ClientToScreen(viewer, &p); int w = S(420), h = S(84);
    SetWindowPos(panel, HWND_TOP, p.x - w / 2, p.y - h - S(24), w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
void showPanel(const TransferStatus& t) {
    if (!shown || IsIconic(viewer)) return;
    bool was = IsWindowVisible(panel) && copying == t.active; copying = t.active; panelUntil = t.active ? 0 : now() + (t.failed ? 12 : 4);
    panelShows = t; SetWindowTextW(panel, t.text.c_str()); InvalidateRect(panel, nullptr, FALSE);
    if (!was) { SetWindowTextW(panelButton, t.active ? L"Cancel" : L"Close"); placePanel(); }
}
LRESULT CALLBACK panelProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND: if (LOWORD(wp) == IDC_CANCELCOPY) { SetForegroundWindow(viewer); SetFocus(viewer); if (copying && session) session->files().cancel(); else ShowWindow(h, SW_HIDE); } return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NOTIFY: if (reinterpret_cast<NMHDR*>(lp)->code == NM_CUSTOMDRAW) return drawButton(*reinterpret_cast<NMCUSTOMDRAW*>(lp)); break;
    case WM_CTLCOLORBTN: return LRESULT(ui::backBrush());
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        { ui::Canvas c(dc, r); auto& t = panelShows; size_t cut = t.text.find(L"\r\n"); RECT a{S(16), S(12), S(308), t.active ? S(32) : r.bottom - S(12)}, b{S(16), S(33), S(308), S(52)};
          if (t.active) { ui::text(c.dc, t.text.substr(0, cut), a, font, ui::kText); if (cut != std::wstring::npos) ui::text(c.dc, t.text.substr(cut + 2), b, smallFont, ui::kDim);
              RECT bar{S(16), S(62), S(308), S(68)}; ui::box(c.dc, bar, S(3), ui::kLine); bar.right = bar.left + int((bar.right - bar.left) * std::clamp(t.fraction, 0.0, 1.0)); if (bar.right > bar.left + S(5)) ui::box(c.dc, bar, S(3), ui::kAccentHot); }
          else { RECT m = a; HGDIOBJ old = SelectObject(c.dc, font); DrawTextW(c.dc, t.text.c_str(), -1, &m, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX); SelectObject(c.dc, old); int k = std::max(0L, (a.bottom - a.top - (m.bottom - m.top)) / 2); a.top += k; ui::text(c.dc, t.text, a, font, t.failed ? ui::kWarn : ui::kText, DT_WORDBREAK | DT_END_ELLIPSIS); } }
        EndPaint(h, &ps); return 0;
    }
    case WM_CLOSE: return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
void buildPanel() {
    panel = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"MacViewPanel", L"MacView file copy", WS_POPUP | WS_BORDER | WS_CLIPCHILDREN, 0, 0, 10, 10, viewer, nullptr, inst, nullptr);
    ui::darkWindow(panel); int round = 2; DwmSetWindowAttribute(panel, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round); COLORREF edge = ui::kLine; DwmSetWindowAttribute(panel, 34 /* DWMWA_BORDER_COLOR */, &edge, sizeof edge);
    panelButton = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE, S(324), S(25), S(80), S(32), panel, HMENU(INT_PTR(IDC_CANCELCOPY)), inst, nullptr);
    SendMessageW(panelButton, WM_SETFONT, WPARAM(font), TRUE);
}
bool toMac(LPARAM lp, int& x, int& y);
void dragMove(POINTL at, bool release) {
    POINT p{at.x, at.y}; ScreenToClient(viewer, &p); int x, y; if (!session || !toMac(MAKELPARAM(p.x, p.y), x, y)) return;
    if (!dragLive) { // the Mac starts a drag of its own at the pointer, with a button press
        dragLive = true; if (!++dragToken) dragToken = 1;
        session->click(x, y, 0, 0); session->offerDrag(dragToken, dragFiles); session->click(x, y, 1, 1);
    } else session->pointer(x, y, 1);
    dragAt = {x, y};
    if (release) {
        dropped[dragToken] = std::move(dragFiles); dragLive = false; dragFiles.clear();
        session->click(x, y, 0, 0); SetTimer(viewer, 3, 8000, nullptr); // no answer is how the Mac says no
    }
}
void dragGone() { if (session && dragLive) { session->endDrag(); session->click(dragAt.x, dragAt.y, 0, 0); } dragLive = false; dragFiles.clear(); }
std::wstring tempRoot() { wchar_t t[MAX_PATH + 1]; GetTempPathW(MAX_PATH, t); return std::wstring(t) + L"MacView files"; }
void cleanTemp() { // what earlier drags left, once whatever took the files has surely finished reading them
    std::wstring root = tempRoot(); WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &f); if (h == INVALID_HANDLE_VALUE) return;
    FILETIME n; GetSystemTimeAsFileTime(&n); auto t = [](FILETIME x) { return uint64_t(x.dwHighDateTime) << 32 | x.dwLowDateTime; };
    do if (!wcsncmp(f.cFileName, L"drag-", 5) && f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY && t(n) > t(f.ftCreationTime) + 864000000000ull) removeTree(root + L"\\" + f.cFileName); while (FindNextFileW(h, &f));
    FindClose(h);
}
// The Mac's drag has left our window: carry it on as a Windows one.
void maybeDragOut() {
    if (draggingOut || !session || !shown || macFiles.empty() || buttons != 1) return;
    POINT p; GetCursorPos(&p); HWND over = WindowFromPoint(p); if (over == viewer || GetAncestor(over, GA_ROOT) == panel || over == bar) return;
    draggingOut = true; PostMessageW(viewer, WM_DRAG_OUT, 0, 0); // not from inside a mouse message
}
void runDragOut() {
    POINT p; GetCursorPos(&p); ScreenToClient(viewer, &p); int x = 0, y = 0; auto from = std::move(macFiles); macFiles.clear();
    if (!session || from.empty() || !toMac(MAKELPARAM(p.x, p.y), x, y)) { draggingOut = false; return; }
    releaseKeys(); buttons = 0; ReleaseCapture(); dragAt = {x, y};
    session->endDrag(); SetTimer(viewer, 4, 600, nullptr); // the Mac lets go of its drag first, and only then the button comes up there, so nothing is moved
    std::wstring root = tempRoot(), dir; CreateDirectoryW(root.c_str(), nullptr); dir = root + L"\\drag-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(GetCurrentProcessId());
    std::vector<std::wstring> to;
    for (auto& f : from) { std::wstring n = windowsName(macLeaf(f)), t = dir + L"\\" + n; size_t dot = n.rfind(L'.'); if (dot == 0) dot = std::wstring::npos;
        for (int i = 2; std::any_of(to.begin(), to.end(), [&](auto& o) { return !_wcsicmp(o.c_str(), t.c_str()); }); i++) t = dir + L"\\" + n.substr(0, dot) + L" " + std::to_wstring(i) + (dot == std::wstring::npos ? L"" : n.substr(dot));
        to.push_back(t); }
    logf("files: %zu file(s) dragged out of the Mac", from.size());
    bool ok = dragOut(viewer, to, [&]() -> std::vector<std::wstring> {
        if (!session || !CreateDirectoryW(dir.c_str(), nullptr)) return {};
        auto job = session->files().download(from, to); ReleaseCapture(); // so that Cancel can be clicked meanwhile
        while (!job->done) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT); MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) { PostQuitMessage(int(m.wParam)); return {}; } TranslateMessage(&m); DispatchMessageW(&m); }
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000 && session) session->files().cancel();
        }
        return job->got;
    });
    logf("files: the drag %s", ok ? "was dropped" : "ended without a drop"); if (!ok) RemoveDirectoryW(dir.c_str());
    draggingOut = false;
}
double shownAt = 0;
void showViewer() {
    shown = true; shownAt = now();
    if (hostTitle == hostName && !macName.empty()) hostTitle = macName;
    if (wantSave && !movedTo.empty()) { // from now on by name, which goes on working when the address changes
        editing = hostName; if (size_t c = hostName.find(L':'); c != std::wstring::npos) movedTo += hostName.substr(c);
        if (hostTitle == hostName) hostTitle = movedTo; hostName = movedTo;
    }
    if (wantSave) { saveMac(hostName, hostTitle == hostName ? L"" : hostTitle, trim(textOf(item(IDC_USER))), savePw); wantSave = false; }
    SecureZeroMemory(savePw.data(), savePw.size() * 2); savePw.clear();
    int vw = renderer->videoW, vh = renderer->videoH; UINT d = GetDpiForWindow(viewer);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(form, MONITOR_DEFAULTTONEAREST), &mi); RECT wa = mi.rcWork, fr{};
    AdjustWindowRectExForDpi(&fr, WS_OVERLAPPEDWINDOW, FALSE, 0, d);
    int fw = fr.right - fr.left, fh = fr.bottom - fr.top; RECT p = Renderer::fit(vw, vh, (wa.right - wa.left) * 9 / 10 - fw, (wa.bottom - wa.top) * 9 / 10 - fh);
    int w = std::min<int>(vw, p.right - p.left) + fw, h = std::min<int>(vh, p.bottom - p.top) + fh;
    SetWindowPos(viewer, HWND_TOP, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h, SWP_NOACTIVATE);
    if (wantFull && !full) toggleFull(); // before it is seen
    ShowWindow(viewer, SW_SHOW); ShowWindow(form, SW_HIDE); SetForegroundWindow(viewer);
    SetWindowTextW(viewer, hostTitle.c_str()); SetTimer(viewer, 1, 1000, nullptr); clipSeq = GetClipboardSequenceNumber();
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
}
void endSession(const std::wstring& message, bool bad) {
    std::wstring note = shown && session && session->files().busy() ? L" A file copy was not finished." : L"";
    bool was = shown; for (int t : {1, 3, 4}) KillTimer(viewer, t); releaseKeys(); shown = false; ShowWindow(panel, SW_HIDE); dragLive = false; dragFiles.clear(); dropped.clear(); macFiles.clear();
    wantSave = false; SecureZeroMemory(savePw.data(), savePw.size() * 2); savePw.clear(); buttons = 0; ReleaseCapture();
    session.reset(); audioOut.reset(); renderer.reset();
    ShowWindow(viewer, SW_HIDE); if (full) toggleFull();
    SetThreadExecutionState(ES_CONTINUOUS);
    if (macCursor) { SetCursor(LoadCursorW(nullptr, IDC_ARROW)); DestroyCursor(macCursor); macCursor = nullptr; }
    loadHosts(); setBusy(false); bool login = message.find(L"did not accept that user name") != std::wstring::npos, home = page == Home;
    if (home && login) { std::wstring name = hostTitle; editMac(hostName, L"Edit " + name); SetFocus(item(IDC_PASS)); } // most likely the password was changed on the Mac
    else if (was || home) showPage(Home);
    setStatus(message + note, bad || !note.empty()); if (page == Edit && bad) Edit_SetSel(item(IDC_PASS), 0, -1); ShowWindow(form, SW_SHOW); SetForegroundWindow(form);
}
bool toMac(LPARAM lp, int& x, int& y) {
    if (!renderer || !renderer->videoW) return false;
    RECT c; GetClientRect(viewer, &c); int vw = renderer->videoW, vh = renderer->videoH; RECT r = Renderer::fit(vw, vh, c.right, c.bottom);
    x = std::clamp(MulDiv(GET_X_LPARAM(lp) - r.left, vw, std::max(1L, r.right - r.left)), 0, vw - 1);
    y = std::clamp(MulDiv(GET_Y_LPARAM(lp) - r.top, vh, std::max(1L, r.bottom - r.top)), 0, vh - 1);
    return true;
}
void button(LPARAM lp, int bit, bool down) {
    int x, y; if (!session || !toMac(lp, x, y)) return;
    if (down) {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; DWORD t = GetMessageTime();
        bool chain = bit == clickButton && t - clickAt <= GetDoubleClickTime() && abs(p.x - clickPos.x) <= GetSystemMetrics(SM_CXDOUBLECLK) && abs(p.y - clickPos.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
        clicks = chain ? std::min(clicks + 1, 7) : 1; clickAt = t; clickPos = p; clickButton = bit;
        buttons |= bit; SetCapture(viewer);
    } else { if (!(buttons & bit)) return; buttons &= ~bit; if (!buttons) ReleaseCapture(); }
    session->click(x, y, buttons, clicks);
}
void setMacCursor(const CursorShape& s) {
    BITMAPV5HEADER h{}; h.bV5Size = sizeof h; h.bV5Width = s.w; h.bV5Height = -s.h; h.bV5Planes = 1; h.bV5BitCount = 32; h.bV5Compression = BI_BITFIELDS;
    h.bV5RedMask = 0xff0000; h.bV5GreenMask = 0xff00; h.bV5BlueMask = 0xff; h.bV5AlphaMask = 0xff000000;
    void* bits = nullptr; HDC dc = GetDC(nullptr); HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&h), DIB_RGB_COLORS, &bits, nullptr, 0); ReleaseDC(nullptr, dc);
    if (!color) return;
    memcpy(bits, s.bgra.data(), s.bgra.size());
    Bytes zero(size_t((s.w + 15) / 16 * 2) * s.h); HBITMAP mask = CreateBitmap(s.w, s.h, 1, 1, zero.data());
    ICONINFO ii{FALSE, DWORD(std::min(s.hx, s.w - 1)), DWORD(std::min(s.hy, s.h - 1)), mask, color};
    HCURSOR c = CreateIconIndirect(&ii); DeleteObject(color); DeleteObject(mask);
    if (!c) return;
    HCURSOR old = macCursor; macCursor = c;
    POINT p; GetCursorPos(&p); if (WindowFromPoint(p) == viewer) SetCursor(c);
    if (old) DestroyCursor(old);
}
void clipboardToMac() {
    DWORD seq = GetClipboardSequenceNumber(); if (seq == clipSeq || !session || !shown) return;
    // Password managers mark what they copy; leave it on this PC.
    if (IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")) || !IsClipboardFormatAvailable(CF_UNICODETEXT)) return;
    // The program that copied, or another clipboard watcher, often still holds the clipboard when we are told about it.
    if (!OpenClipboard(viewer)) {
        if (clipTries++ < 60) SetTimer(viewer, 2, 50, nullptr); else logf("clipboard: another program kept it open; not sent");
        return;
    }
    clipSeq = GetClipboardSequenceNumber();
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (auto p = static_cast<const wchar_t*>(GlobalLock(h))) {
        std::wstring s(p, wcsnlen(p, GlobalSize(h) / 2)); GlobalUnlock(h);
        s.erase(std::remove(s.begin(), s.end(), L'\r'), s.end());
        if (!s.empty() && s.size() < 4u << 20) { std::string u = narrow(s); session->sendClipboard(u); logf("clipboard: sent %zu bytes of text", u.size()); }
    }
    CloseClipboard();
}
void clipboardFromMac(const std::wstring& in) {
    std::wstring s; for (wchar_t c : in) { if (c == L'\n' && (s.empty() || s.back() != L'\r')) s += L'\r'; s += c; }
    bool open = false; for (int i = 0; i < 20 && !(open = OpenClipboard(viewer)); i++) Sleep(10);
    if (!open) { logf("clipboard: another program kept it open; the Mac's text was not copied"); return; }
    EmptyClipboard();
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * 2)) { memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * 2); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    CloseClipboard(); clipSeq = GetClipboardSequenceNumber();
}

LRESULT CALLBACK viewerProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_SESSION_STATUS: { std::unique_ptr<std::wstring> s(reinterpret_cast<std::wstring*>(lp)); if (session && !shown) { progressText = *s; if (page == Home) redrawList(); else setStatus(*s); } return 0; }
    case WM_SESSION_FAILED: { std::unique_ptr<std::wstring> s(reinterpret_cast<std::wstring*>(lp)); if (session) endSession(*s, true); return 0; }
    case WM_SESSION_CLIP: { std::unique_ptr<std::wstring> s(reinterpret_cast<std::wstring*>(lp)); if (session && shown) clipboardFromMac(*s); return 0; }
    case WM_SESSION_CURSOR: { std::unique_ptr<CursorShape> s(reinterpret_cast<CursorShape*>(lp)); if (session) setMacCursor(*s); return 0; }
    case WM_SESSION_NAME: { std::unique_ptr<std::wstring> s(reinterpret_cast<std::wstring*>(lp)); if (session) macName = trim(*s); return 0; }
    case WM_SESSION_MOVED: { std::unique_ptr<std::wstring> s(reinterpret_cast<std::wstring*>(lp)); if (session) movedTo = *s; return 0; }
    case WM_SESSION_DRAG: { std::unique_ptr<std::vector<std::string>> p(reinterpret_cast<std::vector<std::string>*>(lp)); if (session && !dragLive && !draggingOut) { macFiles = std::move(*p); maybeDragOut(); } return 0; }
    case WM_SESSION_FOLDER: {
        std::unique_ptr<std::string> f(reinterpret_cast<std::string*>(lp)); auto it = dropped.find(uint32_t(wp)); if (!session || it == dropped.end()) return 0;
        session->files().upload(*f, std::move(it->second)); dropped.erase(it); if (dropped.empty()) KillTimer(h, 3); return 0;
    }
    case WM_SESSION_COPY: { std::unique_ptr<TransferStatus> t(reinterpret_cast<TransferStatus*>(lp)); if (session) showPanel(*t); return 0; }
    case WM_DRAG_OUT: runDragOut(); return 0;
    case WM_MOVE: if (panel && IsWindowVisible(panel)) placePanel(); return 0;
    case WM_SESSION_PICTURE: if (session && !shown) showViewer(); return 0;
    case WM_DEVICE_LOST: if (session) { // a saved Mac comes straight back, unless that would only go round in circles
        bool again = shown && now() - shownAt > 20 && !session->files().busy(), wasFull = full, muted = audioOut && audioOut->muted; std::wstring host = hostName;
        endSession(L"The graphics driver was reset. Connect again.");
        if (again) for (size_t i = 0; i < saved.size(); i++) if (!_wcsicmp(saved[i].host.c_str(), host.c_str())) {
            logf("reconnecting after the graphics fault"); connectSaved(int(i)); if (session) { wantFull = wasFull; if (audioOut) audioOut->muted = muted; } break; }
    } return 0;
    case WM_HOTKEY: if (full && !IsIconic(h) && inFront()) { releaseKeys(); toggleFull(); } return 0;
    case WM_DISPLAYCHANGE: if (full && !IsIconic(h)) coverScreen(); return 0;
    case WM_TIMER: if (wp == 5) { barTick(); return 0; }
        if (wp == 2) { KillTimer(h, 2); clipboardToMac(); return 0; }
        if (wp == 3) { KillTimer(h, 3); if (!dropped.empty()) { dropped.clear(); TransferStatus t; t.failed = true; t.text = L"The Mac cannot take files there. Drop them on its desktop, a folder or a Finder window."; if (!copying) showPanel(t); } return 0; }
        if (wp == 4) { KillTimer(h, 4); if (session) session->click(dragAt.x, dragAt.y, 0, 0); return 0; }
        if (panelUntil && now() > panelUntil) { panelUntil = 0; ShowWindow(panel, SW_HIDE); }
        if (keepStats && session && renderer) {
        RenderStats r = renderer->takeStats(); MediaStats n = session->takeStats(); wchar_t t[256];
        swprintf(t, 256, L"%s  -  %.0f fps, %.1f Mbit/s, %.0f ms, %llu lost, %llu skipped",
                 hostTitle.c_str(), r.fps, n.mbps, r.latencyMs, n.lost, r.dropped);
        SetWindowTextW(h, t);
        if (r.shown > 20 || n.lost) logf("stats: %.1f fps, %.1f Mbit/s, receive-to-screen %.1f ms, buffer %.1f ms, p99 gap %.1f ms, lost %llu, skipped %llu, sound %llu/s", r.fps, n.mbps, r.latencyMs, r.bufferMs, r.gapP99Ms, n.lost, r.dropped, n.audioPackets);
    } return 0;
    case WM_SIZE: if (renderer && wp != SIZE_MINIMIZED) renderer->resized(); if (panel && wp != SIZE_MINIMIZED && IsWindowVisible(panel)) placePanel(); return 0;
    case WM_PAINT: ValidateRect(h, nullptr); if (renderer) renderer->resized(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(macCursor ? macCursor : LoadCursorW(nullptr, IDC_ARROW)); return TRUE; } break;
    case WM_MOUSEMOVE: { int x, y; if (session && toMac(lp, x, y)) session->pointer(x, y, buttons, clicks); maybeDragOut(); return 0; }
    case WM_LBUTTONDOWN: button(lp, 1, true); return 0; case WM_LBUTTONUP: button(lp, 1, false); return 0;
    case WM_RBUTTONDOWN: button(lp, 2, true); return 0; case WM_RBUTTONUP: button(lp, 2, false); return 0;
    case WM_MBUTTONDOWN: button(lp, 4, true); return 0; case WM_MBUTTONUP: button(lp, 4, false); return 0;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; ScreenToClient(h, &p); int x, y; if (!session || !toMac(MAKELPARAM(p.x, p.y), x, y)) return 0;
        double pts = GET_WHEEL_DELTA_WPARAM(wp) * 60.0 / WHEEL_DELTA; // positive is up, and left, on the Mac's side
        if (m == WM_MOUSEWHEEL) wheelY += pts; else wheelX -= pts;
        int dx = int(wheelX), dy = int(wheelY); wheelX -= dx; wheelY -= dy; if (dx || dy) session->scroll(x, y, dx, dy); return 0;
    }
    case WM_CAPTURECHANGED: if (buttons && session) { int x, y; POINT p; GetCursorPos(&p); ScreenToClient(h, &p); if (toMac(MAKELPARAM(p.x, p.y), x, y)) session->click(x, y, 0, clicks); buttons = 0; } return 0;
    case WM_KILLFOCUS: releaseKeys(); return 0;
    case WM_CLIPBOARDUPDATE: clipTries = 0; clipboardToMac(); return 0;
    case WM_DPICHANGED: { auto r = reinterpret_cast<RECT*>(lp); if (!full) SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE); return 0; }
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_MV_FULL || ((wp & 0xfff0) == SC_MAXIMIZE && session && !full && !IsIconic(h))) { toggleFull(); return 0; } // the maximize button too
        if ((wp & 0xfff0) == SC_MV_MUTE && audioOut) { audioOut->muted = !audioOut->muted; CheckMenuItem(GetSystemMenu(h, FALSE), SC_MV_MUTE, audioOut->muted ? MF_CHECKED : MF_UNCHECKED); return 0; }
        if ((wp & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_CLOSE: if (session) endSession(L"Disconnected."); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

struct Frame { int id; RECT r; }; std::vector<Frame> frames; // the boxes around the text fields
LRESULT CALLBACK formProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(wp); HWND f = GetFocus();
        if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) { for (auto& x : frames) if (x.id == id) InvalidateRect(h, &x.r, FALSE); return 0; }
        if (id == IDOK) { // Enter
            id = GetDlgCtrlID(f); if (id == IDC_LIST && !session) { connectSaved(ListBox_GetCurSel(f)); return 0; }
            if (id != IDC_ADD && id != IDC_SAVE && id != IDC_BACK && id != IDC_UNDO && id != IDC_DISPLAY && id != IDC_LOG) id = page == Home ? (session ? IDC_ADD : 0) : IDC_CONNECT;
        } else if (id == IDCANCEL) id = session ? IDC_CONNECT : page == Edit ? IDC_BACK : 0; // Escape
        else if (HIWORD(wp)) return 0;
        if (id == IDC_LOG) { keepStats = Button_GetCheck(item(IDC_LOG)); store(L"*app", L"log", keepStats ? L"1" : L"0"); return 0; }
        if (session) { if (id == IDC_CONNECT || id == IDC_ADD) endSession(L"Cancelled."); return 0; }
        switch (id) {
        case IDC_CONNECT: startSession(); break; case IDC_SAVE: saveFromForm(); break; case IDC_ADD: editMac(L"", L"Add a Mac"); break;
        case IDC_BACK: showPage(Home); break; case IDC_UNDO: undoRemove(); break; case IDC_DISPLAY: sizeMenu(); break;
        }
        return 0;
    }
    case WM_NOTIFY: if (reinterpret_cast<NMHDR*>(lp)->code == NM_CUSTOMDRAW) return drawButton(*reinterpret_cast<NMCUSTOMDRAW*>(lp)); break;
    case WM_TIMER: endUndo(); if (page == Home && !session) setStatus(L""); return 0;
    case WM_MEASUREITEM: reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = S(76); return TRUE;
    case WM_DRAWITEM: drawSaved(*reinterpret_cast<DRAWITEMSTRUCT*>(lp)); return TRUE;
    case WM_CTLCOLORSTATIC: { // also a text field that is switched off
        HDC dc = HDC(wp); int id = GetDlgCtrlID(HWND(lp)); bool field = id == IDC_HOST || id == IDC_USER || id == IDC_PASS || id == IDC_NAME;
        SetBkColor(dc, field ? ui::kCard : ui::kBack); SetTextColor(dc, id == IDC_TITLE ? ui::kText : id == IDC_STATUS && warn ? ui::kWarn : ui::kDim); return LRESULT(field ? ui::cardBrush() : ui::backBrush());
    }
    case WM_CTLCOLOREDIT: SetBkColor(HDC(wp), ui::kCard); SetTextColor(HDC(wp), ui::kText); return LRESULT(ui::cardBrush());
    case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: return LRESULT(ui::backBrush());
    case WM_LBUTTONDOWN: if (page == Edit) for (auto& f : frames) if (PtInRect(&f.r, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) SetFocus(item(f.id)); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        { ui::Canvas c(dc, r);
          if (page == Edit) for (auto& f : frames) { bool on = GetFocus() == item(f.id); ui::box(c.dc, f.r, S(8), ui::kCard, on ? ui::kAccent : ui::kLine, float(S(on ? 2 : 1))); }
          else if (saved.empty()) {
              RECT t{S(188), S(170), S(252), S(234)}, a{S(24), S(252), S(416), S(280)}, b{S(70), S(284), S(370), S(330)}; ui::box(c.dc, t, S(14), ui::kCard); ui::text(c.dc, ui::kScreen, t, bigGlyphFont, ui::kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
              ui::text(c.dc, L"No Macs yet", a, boldFont, ui::kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE); ui::text(c.dc, L"Add one, and from then on a single click connects to it.", b, font, ui::kDim, DT_CENTER | DT_WORDBREAK); } }
        EndPaint(h, &ps); return 0;
    }
    case WM_CLOSE: if (session) endSession(L""); endUndo(); DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
void buildForm() {
    const int L = 24, W = 392, H = 640;
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h, HFONT f = nullptr) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | style, S(x), S(y), S(w), S(h), form, HMENU(INT_PTR(id)), inst, nullptr); SendMessageW(c, WM_SETFONT, WPARAM(f ? f : font), TRUE); return c;
    };
    auto label = [&](const wchar_t* t, int x, int y, int w) { add(L"STATIC", t, 0, 0xffff, x, y, w, 18, smallFont); };
    auto field = [&](const wchar_t* t, const wchar_t* cue, int id, int x, int y, int w, DWORD style = 0) {
        label(t, x, y, w); frames.push_back({id, {S(x), S(y + 21), S(x + w), S(y + 57)}});
        HWND e = add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | style, id, x + 12, y + 29, w - 24, 20); SendMessageW(e, EM_SETCUEBANNER, TRUE, LPARAM(cue));
    };
    add(L"BUTTON", L"Back", WS_TABSTOP, IDC_BACK, L - 4, 18, 76, 30);
    add(L"STATIC", L"Your Macs", WS_VISIBLE | SS_NOPREFIX | SS_ENDELLIPSIS, IDC_TITLE, L, 22, W, 36, titleFont);
    // the saved Macs
    HWND list = add(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, IDC_LIST, L, 72, W, 392); SetWindowSubclass(list, listProc, 1, 0); SetWindowTheme(list, L"DarkMode_Explorer", nullptr);
    add(L"BUTTON", L"Undo", WS_TABSTOP, IDC_UNDO, L + W - 80, 470, 80, 34);
    add(L"BUTTON", L"Add a Mac", WS_TABSTOP, IDC_ADD, L, 518, W, 42);
    add(L"STATIC", L"To leave full screen: Ctrl+Alt+Enter, or point at the top middle", SS_CENTER, IDC_HINT, L, 570, W, 20, smallFont);
    add(L"BUTTON", L"Show and log frame rate and delay", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_LOG, L, 600, W, 28); keepStats = setting(L"*app", L"log") == L"1"; Button_SetCheck(item(IDC_LOG), keepStats);
    // one Mac
    int y = 106; field(L"Address (IP or name)", L"192.168.1.20", IDC_HOST, L, y, W); y += 68;
    field(L"User name on the Mac", L"", IDC_USER, L, y, 190); field(L"Password", L"", IDC_PASS, L + 202, y, 190, ES_PASSWORD); y += 68;
    field(L"Name in your list (optional)", L"The Mac's own name", IDC_NAME, L, y, W); y += 68;
    label(L"Mac display size", L, y, W); add(L"BUTTON", kSizes[0].name, WS_TABSTOP, IDC_DISPLAY, L, y + 21, W, 36); y += 72;
    add(L"BUTTON", L"Open in full screen", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_FULL, L, y, W, 28); y += 30;
    add(L"BUTTON", L"Use Ctrl as Command (otherwise Alt is Command)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_SWAP, L, y, W, 28); y += 30;
    add(L"BUTTON", L"Save this Mac and its password for one-click connect", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_REMEMBER, L, y, W, 28); y += 40;
    add(L"BUTTON", L"Connect", WS_TABSTOP, IDC_CONNECT, L, y, W - 112, 42); add(L"BUTTON", L"Save", WS_TABSTOP, IDC_SAVE, L + W - 100, y, 100, 42);
    add(L"STATIC", L"", WS_VISIBLE | SS_NOPREFIX, IDC_STATUS, L, 544, W, 44, smallFont);
    SendMessageW(form, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0); // outlines appear once the keyboard is used
    RECT r{0, 0, S(L * 2 + W), S(H)}; AdjustWindowRectExForDpi(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0, dpi);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(form, MONITOR_DEFAULTTOPRIMARY), &mi); int w = r.right - r.left, hh = r.bottom - r.top;
    SetWindowPos(form, nullptr, (mi.rcWork.left + mi.rcWork.right - w) / 2, (mi.rcWork.top + mi.rcWork.bottom - hh) / 2, w, hh, SWP_NOZORDER);
    loadHosts(); showPage(Home);
}
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int) {
    inst = hi; WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); OleInitialize(nullptr); ui::start(); unicodeIni(); cleanTemp();
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES}; InitCommonControlsEx(&icc);
    dpi = GetDpiForSystem();
    font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    titleFont = CreateFontW(-S(24), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    smallFont = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    glyphFont = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe MDL2 Assets"); bigGlyphFont = CreateFontW(-S(20), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe MDL2 Assets");
    boldFont = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    WNDCLASSEXW c{sizeof c}; c.hInstance = hi; c.hCursor = LoadCursorW(nullptr, IDC_ARROW); c.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    c.hIconSm = HICON(LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    c.lpfnWndProc = formProc; c.lpszClassName = L"MacViewForm"; c.hbrBackground = ui::backBrush(); RegisterClassExW(&c);
    c.lpfnWndProc = viewerProc; c.lpszClassName = L"MacViewViewer"; c.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH)); RegisterClassExW(&c);
    c.lpfnWndProc = panelProc; c.lpszClassName = L"MacViewPanel"; c.hbrBackground = ui::backBrush(); RegisterClassExW(&c);
    c.lpfnWndProc = barProc; c.lpszClassName = L"MacViewBar"; RegisterClassExW(&c);
    form = CreateWindowExW(0, L"MacViewForm", L"MacView", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT, 0, 400, 400, nullptr, nullptr, hi, nullptr);
    viewer = CreateWindowExW(0, L"MacViewViewer", L"MacView", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, 0, 1280, 720, nullptr, nullptr, hi, nullptr);
    ui::darkWindow(form); ui::darkWindow(viewer);
    HMENU sys = GetSystemMenu(viewer, FALSE); AppendMenuW(sys, MF_SEPARATOR, 0, nullptr); AppendMenuW(sys, MF_STRING, SC_MV_FULL, L"Full screen\tCtrl+Alt+Enter"); AppendMenuW(sys, MF_STRING, SC_MV_MUTE, L"Mute");
    AddClipboardFormatListener(viewer); buildPanel(); buildBar(); dragToken = GetTickCount() | 1;
    acceptDrops(viewer, {[](const std::vector<std::wstring>& p) { if (!session || !shown || draggingOut || dragLive || buttons || !session->takesFiles()) return false; dragFiles = p; return true; },
        [](POINTL p) { dragMove(p, false); }, [](POINTL p) { dragMove(p, true); }, [] { dragGone(); }});
    buildForm(); ShowWindow(form, SW_SHOW);
    hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyHook, hi, 0);
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) if (!IsDialogMessageW(form, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    UnhookWindowsHookEx(hook); return 0;
}
