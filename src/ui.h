#pragma once
#include "util.h"
// The dark look: colours, and the few shapes the windows are drawn from.
namespace ui {
constexpr COLORREF kBack = RGB(24, 25, 29), kCard = RGB(36, 38, 44), kCardHot = RGB(46, 49, 57), kPressed = RGB(31, 33, 38), kLine = RGB(62, 66, 76),
    kText = RGB(240, 241, 244), kDim = RGB(160, 165, 176), kOff = RGB(104, 108, 118), kAccent = RGB(64, 108, 240), kAccentHot = RGB(82, 124, 250), kWarn = RGB(255, 184, 92);
constexpr COLORREF kNone = CLR_INVALID;
// Glyphs of Segoe MDL2 Assets, which every Windows 10 and 11 has.
constexpr const wchar_t *kScreen = L"\xe7f4", *kBackArrow = L"\xe72b", *kPlus = L"\xe710", *kMore = L"\xe712", *kDown = L"\xe70d", *kTick = L"\xe73e";
void start();                 // before the first window
void darkWindow(HWND h);      // title bar
HBRUSH backBrush(); HBRUSH cardBrush();
void box(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF line = kNone, float width = 1);
void text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
// Draws off screen, then shows it in one go.
struct Canvas { HDC to, dc; RECT r; HBITMAP bmp; HGDIOBJ old; Canvas(HDC target, const RECT& area); ~Canvas(); };
bool keyboardCues(HWND h);    // whether focus should be outlined
}
