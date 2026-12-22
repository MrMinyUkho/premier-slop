#pragma once
#include <cstdio>
inline int failures = 0;
#define CHECK(x) \
    do { if (!(x)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
inline int finish(const char* name) {
    if (failures) std::printf("%s: %d check(s) failed\n", name, failures);
    else std::printf("%s: all passed\n", name);
    return failures != 0;
}
