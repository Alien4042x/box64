// SPDX-License-Identifier: MIT
#include <stdint.h>
#ifdef TEST_LIBRARY
__declspec(dllexport) uint32_t mix(uint32_t x)
{
    for (uint32_t i = 0; i < 5000; ++i)
        x = (x ^ (x >> 13)) * 1664525u + i + 1013904223u;
    return x;
}
#else
#include <windows.h>
#include <stdio.h>
typedef uint32_t (*mix_fn)(uint32_t);

int main(void)
{
    for (int i = 0; i < 2; ++i) {
        HMODULE module = LoadLibraryA("cache-probe.dll");
        if (!module) return 1;
        mix_fn mix = (mix_fn)GetProcAddress(module, "mix");
        if (!mix || mix(17) != 0xaa09a4abu) return 2;
        if (!FreeLibrary(module)) return 3;
    }
    puts("DLL_DONE rounds=2");
    return 0;
}
#endif
