#pragma once
#include <cstdio>

// Set before the worker starts; keep command-line JSON stdout separate
// from ordinary Debug diagnostics.
inline bool debug_log_stderr = false;
// Routine diagnostics; release builds do not even evaluate arguments.
#ifdef DEBUG
#define dbgprintf(...) (std::fprintf(debug_log_stderr ? stderr : stdout, __VA_ARGS__))
#define dbgfprintf(...) (std::fprintf(__VA_ARGS__))
#else
#define dbgprintf(...) ((void)0)
#define dbgfprintf(...) ((void)0)
#endif

// Explicit CPU tracing remains independent of the build configuration.

void debug_log(const char* fmt, ...);
void debug_log_close_file();