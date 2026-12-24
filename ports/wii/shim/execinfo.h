// The Wii has no backtrace (util/log.cpp's crash reports): no frames.
#pragma once
static inline int backtrace(void**, int) { return 0; }
static inline char** backtrace_symbols(void* const*, int) { return 0; }
