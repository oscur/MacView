#pragma once
#include "util.h"
#include <atomic>

// Looks for a Mac that announces Screen Sharing on this network and still claims the given IPv4 address, and returns
// the name it answers to ("Mac-mini.local"), or nothing. A Mac moved to another network can keep an address that no
// longer leads to it, while its name still does.
std::string findMacByAddress(const std::string& ipv4, const std::atomic<bool>& quit, double seconds);
