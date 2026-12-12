// SPDX-License-Identifier: MIT
#ifndef BOX64_DARWIN_CACHE_HOST_H
#define BOX64_DARWIN_CACHE_HOST_H
#include <stdint.h>

// Both providers and the Unix companion have 64-bit pointers.
#define DARWIN_CACHE_ABI 2
#define DARWIN_CACHE_QUERY 0
#define DARWIN_CACHE_OPEN 1
#define DARWIN_CACHE_COMMIT 2
#define DARWIN_CACHE_PREPARE 3
#define DARWIN_CACHE_LIMIT (32u << 20)
#define DARWIN_CACHE_HEADER 88u

struct darwin_cache_request {
    uint32_t size, version;
    uint32_t bits, pages, mode, path_bytes;
    const void* path;
    const void* exe;
    const void* provider;
    uint64_t exe_size, provider_size;
    // Host results. A miss or rejected input supplies no buffer.
    void* output;
    const void* input;
    uint32_t input_size, rejected;
};

struct darwin_cache_commit {
    uint32_t size, version, used, reserved;
};

#endif
