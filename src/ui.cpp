#include "ui.h"
#include <algorithm>
#include <dwmapi.h>
#include <objidl.h>
namespace Gdiplus { using std::max; using std::min; }
#include <gdiplus.h>

namespace ui {
static Gdiplus::Color color(COLORREF c) { return {255, GetRValue(c), GetGValue(c), GetBValue(c)}; }
void start() {
    static ULONG_PTR token; Gdiplus::GdiplusStartupInput in; Gdiplus::GdiplusStartup(&token, &in, nullptr);
    // Dark menus and scroll bars: exported without a name since Windows 10 1903. Without it they are simply light.
    if (HMODULE m = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        if (auto mode = reinterpret_cast<int(WINAPI*)(int)>(GetProcAddress(m, MAKEINTRESOURCEA(135)))) mode(2);
        if (auto flush = reinterpret_cast<void(WINAPI*)()>(GetProcAddress(m, MAKEINTRESOURCEA(136)))) flush();
    }
}
void darkWindow(HWND h) {
    BOOL on = TRUE; DwmSetWindowAttribute(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &on, sizeof on);
    COLORREF c = kBack; DwmSetWindowAttribute(h, 35 /* DWMWA_CAPTION_COLOR, Windows 11 */, &c, sizeof c);
}
HBRUSH backBrush() { static HBRUSH b = CreateSolidBrush(kBack); return b; }
HBRUSH cardBrush() { static HBRUSH b = CreateSolidBrush(kCard); return b; }
void box(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF line, float width) {
    Gdiplus::Graphics g(dc); g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias); g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    float in = line == kNone ? 0 : width / 2, x = r.left + in, y = r.top + in, w = r.right - r.left - 2 * in, h = r.bottom - r.top - 2 * in, d = std::min({radius * 2.0f, w, h});
    Gdiplus::GraphicsPath p; p.AddArc(x, y, d, d, 180, 90); p.AddArc(x + w - d, y, d, d, 270, 90); p.AddArc(x + w - d, y + h - d, d, d, 0, 90); p.AddArc(x, y + h - d, d, d, 90, 90); p.CloseFigure();
    if (fill != kNone) { Gdiplus::SolidBrush b(color(fill)); g.FillPath(&b, &p); }
    if (line != kNone) { Gdiplus::Pen n(color(line), width); g.DrawPath(&n, &p); }
}
void text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT flags) {
    HGDIOBJ old = SelectObject(dc, f); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, c); DrawTextW(dc, s.c_str(), int(s.size()), &r, flags | DT_NOPREFIX); SelectObject(dc, old);
}
Canvas::Canvas(HDC target, const RECT& area) : to(target), dc(CreateCompatibleDC(target)), r(area), bmp(CreateCompatibleBitmap(target, area.right - area.left, area.bottom - area.top)), old(SelectObject(dc, bmp)) {
    SetViewportOrgEx(dc, -r.left, -r.top, nullptr); FillRect(dc, &r, backBrush());
}
Canvas::~Canvas() { GdiFlush(); BitBlt(to, r.left, r.top, r.right - r.left, r.bottom - r.top, dc, r.left, r.top, SRCCOPY); SelectObject(dc, old); DeleteObject(bmp); DeleteDC(dc); }
bool keyboardCues(HWND h) { return !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS); }
}
