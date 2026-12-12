// SPDX-License-Identifier: MIT
#ifndef BOX64_DARWIN_PE_CACHE_H
#define BOX64_DARWIN_PE_CACHE_H

#if defined(BOX64EC_DARWIN_WINE) || defined(WOWBOX64_DARWIN_WINE)
#include <stddef.h>
#include <stdint.h>

void DarwinCacheInit(void);
void DarwinCacheUnmap(uintptr_t start, size_t length);
int DarwinCacheRegion(uintptr_t addr, uintptr_t* base, size_t* size);
#endif
#endif
