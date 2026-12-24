#pragma once
#include "util.h"
// A zlib stream inflated to at most `limit` bytes. Tolerates a stream ended by a sync flush.
Bytes zlibInflate(const uint8_t* p, size_t n, size_t limit);
// The next piece of one long stream, each piece ending in a sync flush. `window` carries the history between calls.
Bytes zlibInflateNext(const uint8_t* p, size_t n, size_t limit, Bytes& window, bool first);
// A valid zlib stream of stored (uncompressed) blocks.
Bytes zlibStore(const Bytes& data);
Bytes zlibPack(const Bytes& data); // compresses, and ends with a sync flush instead of a last block: the only form the Mac's clipboard accepts
