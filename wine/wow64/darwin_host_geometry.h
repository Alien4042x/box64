#ifndef WOWBOX64_DARWIN_HOST_GEOMETRY_H
#define WOWBOX64_DARWIN_HOST_GEOMETRY_H

#include <stdint.h>

#define WOWBOX64_HOST_GEOMETRY_VERSION 1
#define WOWBOX64_GET_HOST_GEOMETRY 0

struct wowbox64_host_geometry {
    uint32_t size;
    uint32_t version;
    uint32_t page_size;
    uint32_t native_pid;
};

#endif
