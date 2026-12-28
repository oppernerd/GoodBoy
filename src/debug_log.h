#pragma once
#include <cstdio>

// Routine diagnostics; release builds do not even evaluate arguments.
#ifdef DEBUG
#define dbgprintf(...) (std::printf(__VA_ARGS__))
#define dbgfprintf(...) (std::fprintf(__VA_ARGS__))
#else
#define dbgprintf(...) ((void)0)
#define dbgfprintf(...) ((void)0)
#endif

// Explicit CPU tracing remains independent of the build configuration.

void debug_log(const char* fmt, ...);
void debug_log_close_file();