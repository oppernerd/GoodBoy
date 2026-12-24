#pragma once

// Keep uncommon host code out of the hot dispatcher. No guest timing
// depends on this hint. The Windows spelling is supported by MSVC,
// clang-cl and MinGW; GCC/Clang on non-Windows use the GNU spelling.
#ifdef _WIN32
#define GOODBOY_NOINLINE __declspec(noinline)
#else
#define GOODBOY_NOINLINE __attribute__((noinline))
#endif
