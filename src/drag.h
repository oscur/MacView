#pragma once
#include "util.h"
#include <ole2.h>
#include <functional>

// Files dragged from Windows over a window.
struct DropEvents {
    std::function<bool(const std::vector<std::wstring>&)> enter; // whether they can be taken
    std::function<void(POINTL)> over, drop;
    std::function<void()> leave;
};
void acceptDrops(HWND h, DropEvents ev);
// Starts a Windows drag of files that do not exist yet, with the mouse button already down. When the button is
// released over something that takes files, `fetch` makes them and returns those that arrived. True if they were dropped.
bool dragOut(HWND h, const std::vector<std::wstring>& paths, std::function<std::vector<std::wstring>()> fetch);
