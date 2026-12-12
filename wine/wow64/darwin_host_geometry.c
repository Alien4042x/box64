#include "darwin_host_geometry.h"

#include <unistd.h>
#include "darwin_cache_host.h"

int32_t darwin_cache_open(void*);
int32_t darwin_cache_commit(void*);
int32_t darwin_cache_prepare(void*);

static int32_t get_host_geometry(void *args)
{
    struct wowbox64_host_geometry *geometry = args;
    // A caller probes slot zero before using the additional entry points.
    // Older helpers reject version 2 without indexing beyond their table.
    if (geometry && geometry->size == sizeof(*geometry) && geometry->version == DARWIN_CACHE_ABI) {
        geometry->native_pid = getpid();
        return 0;
    }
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
    [DARWIN_CACHE_OPEN] = darwin_cache_open,
    [DARWIN_CACHE_COMMIT] = darwin_cache_commit,
    [DARWIN_CACHE_PREPARE] = darwin_cache_prepare,
};
