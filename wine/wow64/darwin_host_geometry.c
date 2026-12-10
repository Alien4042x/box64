#include "darwin_host_geometry.h"

#include <unistd.h>

static int32_t get_host_geometry(void *args)
{
    struct wowbox64_host_geometry *geometry = args;
    if (!geometry || geometry->size != sizeof(*geometry) ||
        geometry->version != WOWBOX64_HOST_GEOMETRY_VERSION)
        return (int32_t)0xc000000d; /* STATUS_INVALID_PARAMETER */

    int page_size = getpagesize();
    if ((page_size != 4096 && page_size != 16384) || page_size != sysconf(_SC_PAGESIZE))
        return (int32_t)0xc00000bb; /* STATUS_NOT_SUPPORTED */

    geometry->page_size = page_size;
    geometry->native_pid = getpid();
    return 0;
}

__attribute__((visibility("default")))
int32_t (*const __wine_unix_call_funcs[])(void *) = {
    [WOWBOX64_GET_HOST_GEOMETRY] = get_host_geometry,
};
