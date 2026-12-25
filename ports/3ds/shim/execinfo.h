// No backtrace here (util/log.cpp's crash reports): no frames. (game.cpp writes down every throw with its callers.)
#pragma once
static inline int backtrace(void**, int) { return 0; }
static inline char** backtrace_symbols(void* const*, int) { return 0; }
