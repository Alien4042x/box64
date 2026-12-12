// SPDX-License-Identifier: MIT
// Native macOS storage for the Darwin Wine providers. This code never makes
// the file executable. Each process owns one independent main-image session.
#include "darwin_cache_host.h"
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define TAG_LEN CC_SHA256_DIGEST_LENGTH

static struct {
    int dir;
    char name[80];
    unsigned char key[TAG_LEN];
    unsigned char* output;
} session = { .dir = -1 };

static int private_dir(int parent, const char* name, int create)
{
    if (create && mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    int fd = openat(parent, name, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat s;
    if (fstat(fd, &s) || s.st_uid != getuid() || (s.st_mode & 077)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int cache_dir(int create)
{
    const char* home = getenv("HOME");
    char path[PATH_MAX];
    if (!home || home[0] != '/' || (size_t)snprintf(path, sizeof(path), "%s/Library/Caches", home) >= sizeof(path))
        return -1;
    int parent = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (parent < 0) return -1;
    int dir = private_dir(parent, "Box64-PE", create);
    close(parent);
    return dir;
}

static int open_owned(int dir, const char* name, size_t min_size, size_t max_size, size_t* length)
{
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_uid != getuid() || s.st_nlink != 1
        || (s.st_mode & 077) || s.st_size < 0 || (uint64_t)s.st_size < min_size || (uint64_t)s.st_size > max_size) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    *length = s.st_size;
    return fd;
}

static int write_all(int fd, const unsigned char* data, size_t len)
{
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        data += n;
        len -= n;
    }
    return 0;
}

static int temporary(int dir, char name[48])
{
    snprintf(name, 48, ".tmp-%08x%08x%08x", arc4random(), arc4random(), arc4random());
    return openat(dir, name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
}

static int master_key(int dir, unsigned char* key, int create)
{
    size_t size;
    int fd = open_owned(dir, ".auth", TAG_LEN, TAG_LEN, &size);
    if (fd < 0 && errno == ENOENT && create) {
        // Competing first launches must all use the same complete key.
        char tmp[48];
        fd = temporary(dir, tmp);
        if (fd < 0) return -1;
        arc4random_buf(key, TAG_LEN);
        int failed = write_all(fd, key, TAG_LEN) || fsync(fd)
            || (renameatx_np(dir, tmp, dir, ".auth", RENAME_EXCL) && errno != EEXIST);
        close(fd);
        unlinkat(dir, tmp, 0);
        if (failed) return -1;
        fd = open_owned(dir, ".auth", TAG_LEN, TAG_LEN, &size);
    }
    if (fd < 0) return -1;
    int ok = read(fd, key, TAG_LEN) == TAG_LEN;
    close(fd);
    return ok ? 0 : -1;
}

static void identify(struct darwin_cache_request* r, const unsigned char* master)
{
    // Stable filename per prefix, guest architecture and executable path.
    // Bind contents to both binaries. Replacing either invalidates this slot.
    unsigned char context[3][TAG_LEN];
    const char* prefix = getenv("WINEPREFIX");
    if (!prefix) prefix = "";
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    CC_SHA256_Update(&hash, prefix, (CC_LONG)strlen(prefix) + 1);
    CC_SHA256_Update(&hash, &r->bits, sizeof(r->bits));
    CC_SHA256_Update(&hash, &r->pages, sizeof(r->pages));
    CC_SHA256_Update(&hash, r->path, r->path_bytes);
    CC_SHA256_Final(context[0], &hash);
    int pos = snprintf(session.name, sizeof(session.name), "%u-", r->bits);
    for (unsigned i = 0; i < TAG_LEN; ++i)
        snprintf(session.name + pos + 2*i, 3, "%02x", context[0][i]);
    memcpy(session.name + pos + 2*TAG_LEN, ".bpc", 5);
    CC_SHA256(r->exe, (CC_LONG)r->exe_size, context[1]);
    CC_SHA256(r->provider, (CC_LONG)r->provider_size, context[2]);
    CCHmac(kCCHmacAlgSHA256, master, TAG_LEN, context, sizeof(context), session.key);
}

static void load_input(struct darwin_cache_request* r)
{
    size_t size;
    int fd = open_owned(session.dir, session.name, TAG_LEN + DARWIN_CACHE_HEADER,
                        TAG_LEN + DARWIN_CACHE_LIMIT, &size);
    if (fd < 0) {
        r->rejected = errno != ENOENT;
        return;
    }
    const unsigned char* map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    r->rejected = 1;
    if (map == MAP_FAILED) return;
    unsigned char tag[TAG_LEN];
    CCHmac(kCCHmacAlgSHA256, session.key, TAG_LEN, map + TAG_LEN, size - TAG_LEN, tag);
    if (timingsafe_bcmp(tag, map, TAG_LEN)) {
        munmap((void*)map, size);
        return;
    }
    r->rejected = 0;
    r->input = map + TAG_LEN;
    r->input_size = size - TAG_LEN;
}

int32_t darwin_cache_open(void* args)
{
    struct darwin_cache_request* r = args;
    if (!r || r->size != sizeof(*r) || r->version != DARWIN_CACHE_ABI || session.dir >= 0
        || (r->mode != 1 && r->mode != 2) || (r->bits != 32 && r->bits != 64)
        || !r->path || !r->path_bytes || r->path_bytes > 65534 || !r->exe || !r->provider
        || !r->exe_size || !r->provider_size || r->exe_size > UINT32_MAX || r->provider_size > UINT32_MAX)
        return -1;
    r->input = NULL;
    r->output = NULL;
    r->rejected = r->input_size = 0;
    int write_mode = r->mode == 1;
    int dir = cache_dir(write_mode);
    if (dir < 0) return !write_mode && errno == ENOENT ? 0 : -1;
    unsigned char master[TAG_LEN];
    if (master_key(dir, master, write_mode)) {
        int missing = !write_mode && errno == ENOENT;
        close(dir);
        return missing ? 0 : -1;
    }
    session.dir = dir;
    identify(r, master);
    memset_s(master, sizeof(master), 0, sizeof(master));
    load_input(r);
    return 0;
}

// A warm hit requires no temporary file or writable cache mapping.
int32_t darwin_cache_prepare(void* args)
{
    struct darwin_cache_request* r = args;
    if (!r || r->size != sizeof(*r) || r->version != DARWIN_CACHE_ABI || r->mode != 1
        || session.dir < 0 || session.output) return -1;
    char tmp[48];
    int fd = temporary(session.dir, tmp);
    if (fd < 0) return -1;
    // Unlink before translating. A kill or crash cannot publish the file.
    void* data = MAP_FAILED;
    if (!unlinkat(session.dir, tmp, 0) && !ftruncate(fd, DARWIN_CACHE_LIMIT))
        data = mmap(NULL, DARWIN_CACHE_LIMIT, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (data == MAP_FAILED) return -1;
    session.output = r->output = data;
    return 0;
}

int32_t darwin_cache_commit(void* args)
{
    const struct darwin_cache_commit* c = args;
    if (!c || c->size != sizeof(*c) || c->version != DARWIN_CACHE_ABI || !session.output
        || c->used <= DARWIN_CACHE_HEADER || c->used > DARWIN_CACHE_LIMIT) return -1;
    int dir = session.dir;
    char tmp[48];
    int fd = temporary(dir, tmp);
    if (fd < 0) return -1;
    unsigned char tag[TAG_LEN];
    CCHmac(kCCHmacAlgSHA256, session.key, TAG_LEN, session.output, c->used, tag);
    int failed = write_all(fd, tag, TAG_LEN) || write_all(fd, session.output, c->used) || fsync(fd);
    if (close(fd)) failed = 1;
    if (!failed && !renameat(dir, tmp, dir, session.name)) return 0;
    unlinkat(dir, tmp, 0);
    return -1;
}
