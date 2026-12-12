// SPDX-License-Identifier: MIT
// ARM64 Wine PE translations. Included by dynarec_native.c on Darwin.
// Both the native companion and the optional test launcher authenticate
// generations. Read-only inputs are never executed or patched in place.
#include <winternl.h>
#include "wine/compiler.h"
#include "darwin_pe_cache.h"
#include "darwin_cache_host.h"
#include "../../wine/wow64/darwin_host_geometry.h"

NTSTATUS WINAPI NtAreMappedFilesTheSame(void*, void*);
NTSTATUS WINAPI NtCreateSection(HANDLE*, ACCESS_MASK, OBJECT_ATTRIBUTES*, LARGE_INTEGER*, ULONG, ULONG, HANDLE);
NTSTATUS WINAPI NtMapViewOfSection(
    HANDLE, HANDLE, void**, ULONG_PTR, SIZE_T, LARGE_INTEGER*, SIZE_T*, ULONG, ULONG, ULONG);
NTSTATUS WINAPI NtUnmapViewOfSection(HANDLE, void*);
void WINAPI A_SHAInit(void*);
void WINAPI A_SHAUpdate(void*, const unsigned char*, ULONG);
void WINAPI A_SHAFinal(void*, void*);

#define PE_LIMIT DARWIN_CACHE_LIMIT
#define PE_SLOTS (1u << 17)
#define PE_VERSION 2u
#define PE_MODULES 5 // main image and at most four explicitly selected DLLs
#ifdef BOX64EC
#define PE_BITS 64u
#else
#define PE_BITS 32u
#endif

// No dynablock pointers, JIT addresses, allocator state or executable mappings on disk.
typedef struct {
    uint32_t magic, version, bits, pages;
    uint64_t features, flags;
    uint32_t image_size, text_start, text_end, reserved;
    uint32_t used, entries, hits, misses, changed, skipped, full, invalid;
    uint64_t base;
} pe_header;
typedef struct {
    uint32_t total, rva, guest, native, prefix, instructions;
    uint32_t literals, instbytes, arch, returns, relocs, hash;
} pe_record;
_Static_assert(sizeof(pe_header) == DARWIN_CACHE_HEADER && sizeof(pe_record) == 48, "cache layout");
typedef struct {
    uintptr_t base;
    uint32_t image, first, last;
    pe_header* stats;
    const unsigned char* input;
    uint32_t* index; // byte offsets in input or stats, zero denotes an empty slot
    unsigned slots;
    int writing, detached, unity;
    void* file_view;
} pe_module;
static pe_module pe_modules[PE_MODULES];
static unsigned pe_count;

static uint64_t pe_options(void)
{
    uint64_t x = 14695981039346656037ull;
#define INTEGER(NAME, name, def, min, max, wine, dc)                                                                 \
    if ((wine) && strcmp(#NAME, "BOX64_DYNACACHE") && strcmp(#NAME, "BOX64_LOG")) {                                  \
        x ^= (uint64_t)box64env.name;                                                                                \
        x *= 1099511628211ull;                                                                                       \
    }
#define INTEGER64(NAME, name, def, wine, dc) INTEGER(NAME, name, def, 0, 0, wine, dc)
#define BOOLEAN(NAME, name, def, wine, dc) INTEGER64(NAME, name, def, wine, dc)
#define ADDRESS(NAME, name, wine, dc) INTEGER64(NAME, name, 0, wine, dc)
#define STRING(NAME, name, wine, dc)                                                                                 \
    if ((wine) && box64env.name) {                                                                                   \
        const unsigned char* s = (void*)box64env.name;                                                               \
        do {                                                                                                         \
            x ^= *s;                                                                                                 \
            x *= 1099511628211ull;                                                                                   \
        } while (*s++);                                                                                              \
    }
    ENVSUPER()
#undef INTEGER
#undef INTEGER64
#undef BOOLEAN
#undef ADDRESS
#undef STRING
    return x ^ (uint64_t)BOX64ENV(unity);
}

static int pe_range(const pe_module* p, uintptr_t addr, size_t size)
{
    uintptr_t rva = addr - p->base;
    return rva >= p->first && rva < p->last && size <= p->last - rva;
}

static int pe_active(const pe_module* p) { return p && p->index && !__atomic_load_n(&p->detached, __ATOMIC_ACQUIRE); }

// Unmap notifications may race a translation. Never recycle a module slot or
// release memory here. The process owns the mappings until exit.
void DarwinCacheUnmap(uintptr_t start, size_t length)
{
    for (unsigned i = 0; i < pe_count; ++i) {
        pe_module* p = &pe_modules[i];
        uintptr_t base = __atomic_load_n(&p->base, __ATOMIC_ACQUIRE);
        if (base && (base - start < length || start - base < p->image))
            __atomic_store_n(&p->detached, 1, __ATOMIC_RELEASE);
    }
}

int DarwinCacheRegion(uintptr_t addr, uintptr_t* base, size_t* size)
{
    for (unsigned i = 0; i < pe_count; ++i) {
        const pe_module* p = &pe_modules[i];
        if (p->base && pe_active(p) && pe_range(p, addr, 1)) {
            *base = p->base;
            *size = p->image;
            return 1;
        }
    }
    return 0;
}

static int pe_image(pe_module* p, uintptr_t base)
{
    MEMORY_BASIC_INFORMATION m;
    if (!base || NtQueryVirtualMemory(NtCurrentProcess(), (void*)base, MemoryBasicInformation, &m, sizeof(m), NULL)
        || (uintptr_t)m.AllocationBase != base || m.Type != MEM_IMAGE || m.State != MEM_COMMIT
        || m.RegionSize < sizeof(IMAGE_DOS_HEADER) || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return 0;
    IMAGE_DOS_HEADER* dos = (void*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || (size_t)dos->e_lfanew + 256 > m.RegionSize)
        return 0;
    IMAGE_NT_HEADERS32* nt = (void*)(base + dos->e_lfanew);
    IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->FileHeader.Machine != (PE_BITS == 64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386)
        || nt->OptionalHeader.Magic != (PE_BITS == 64 ? 0x20b : 0x10b)
        || (uintptr_t)(sections + nt->FileHeader.NumberOfSections) > base + m.RegionSize)
        return 0;
    // SizeOfImage has the same offset in PE32 and PE32+.
    uint32_t size = nt->OptionalHeader.SizeOfImage;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        IMAGE_SECTION_HEADER* s = sections + i;
        if (memcmp(s->Name, ".text\0\0\0", 8) || !(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)
            || (s->Characteristics & IMAGE_SCN_MEM_WRITE) || !s->Misc.VirtualSize || s->VirtualAddress >= size
            || s->Misc.VirtualSize > size - s->VirtualAddress)
            continue;
        p->image = size;
        p->first = s->VirtualAddress;
        p->last = p->first + s->Misc.VirtualSize;
        __atomic_store_n(&p->base, base, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

// File I/O is confined to process initialization, outside FillBlock and its locks.
static const char* pe_setting(unsigned id, const char* key)
{
    char name[48];
    if (id)
        sprintf(name, "BOX64_PE_%s_%u", key, id);
    else
        sprintf(name, "BOX64_PE_%s", key);
    static char value[1024];
    DWORD n = GetEnvironmentVariableA(name, value, sizeof(value));
    return n && n < sizeof(value) ? value : NULL;
}

// Keep a single read-only page for each selected DLL. Wine can then match
// the actual image to its backing file, even across drive aliases.
static void* pe_map(unsigned id, const char* key, size_t* bytes)
{
    int output = !strcmp(key, "OUT");
    int image = !strcmp(key, "NAME");
    const char* path = pe_setting(id, key);
    if (!path || !*path) return NULL;
    DWORD access = output ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    HANDLE f = CreateFileA(path, access, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    FILE_STANDARD_INFORMATION info;
    IO_STATUS_BLOCK io;
    HANDLE sec;
    ULONG prot = output ? PAGE_READWRITE : PAGE_READONLY;
    DWORD rights = output ? SECTION_MAP_READ | SECTION_MAP_WRITE : SECTION_MAP_READ;
    if (NtQueryInformationFile(f, &io, &info, sizeof(info), FileStandardInformation)
        || info.EndOfFile.QuadPart < (int64_t)sizeof(pe_header) || (!image && info.EndOfFile.QuadPart > PE_LIMIT)
        || (output && info.EndOfFile.QuadPart != PE_LIMIT)
        || NtCreateSection(&sec, rights, NULL, NULL, prot, SEC_COMMIT, f)) {
        NtClose(f);
        return NULL;
    }
    NtClose(f);
    void* v = NULL;
    SIZE_T size = image ? 4096 : 0;
    NTSTATUS st = NtMapViewOfSection(sec, NtCurrentProcess(), &v, 0, 0, NULL, &size, 2, 0, prot);
    NtClose(sec);
    if (st) return NULL;
    if (!image && size < (size_t)info.EndOfFile.QuadPart) {
        NtUnmapViewOfSection(NtCurrentProcess(), v);
        return NULL;
    }
    if (bytes) *bytes = info.EndOfFile.QuadPart;
    return v;
}

static size_t pe_pad(size_t n) { return (n + 7) & ~(size_t)7; }
static size_t pe_bytes(const pe_record* r)
{
    return pe_pad(sizeof(*r) + pe_pad(r->guest) + (size_t)r->native + 8ull * r->literals + r->instbytes
        + pe_pad(r->arch) + 4ull * r->returns + 4ull * r->relocs);
}

static unsigned pe_lookup(const pe_module* p, uint32_t rva)
{
    const unsigned char* data = p->input ? p->input : (const unsigned char*)p->stats;
    unsigned slot = ((rva * 2654435761u) >> 15) & (p->slots - 1);
    // The index is private, populated here and never more than half full.
    while (p->index[slot]) {
        const pe_record* r = (const void*)(data + p->index[slot]);
        if (r->rva == rva) break;
        slot = (slot + 1) & (p->slots - 1);
    }
    return slot;
}

// Validate patch locations before calling the existing relocation engine.
// Every literal must be accounted for. Unsupported tables revert to a normal JIT miss.
static int pe_relocs(const pe_module* p, const pe_record* r, const uint32_t* list, uint64_t* table, int saving)
{
    if (r->literals > 256 || r->relocs > 512) return 0;
    uint8_t seen[256] = { 0 };
    for (unsigned i = 0; i < r->relocs; i++) {
        uint32_t w = list[i], idx = w >> 16, value = (w >> 8) & 255;
        if (idx >= r->literals || seen[idx]++) return 0;
        switch (w & 255) {
            case RELOC_TBL64C:
                if (value >= const_last) return 0;
                if (saving && table[idx] != getConst(value)) return 0;
                if (saving) table[idx] = 0;
                break;
            case RELOC_TBL64ADDR:
                if (saving) table[idx] -= p->base;
                if (table[idx] >= p->image) return 0;
                break;
            case RELOC_TBL64RETENDBL:
                if ((uint64_t)r->rva + r->guest + value >= p->image) return 0;
                if (saving) table[idx] = 0;
                break;
            case RELOC_TBL64TBLJMPH:
                if (++i >= r->relocs || (list[i] & 255) != RELOC_TBL64TBLJMPL
                    || ((value << 24) | (list[i] >> 8)) >= p->image)
                    return 0;
                if (saving) table[idx] = 0;
                break;
            default:
                return 0;
        }
    }
    for (unsigned i = 0; i < r->literals; i++)
        if (!seen[i]) return 0;
    return 1;
}

static int pe_valid(const pe_module* p, const pe_record* r, size_t left)
{
    if (left < sizeof(*r) || !r->guest || r->guest > 65536 || !pe_range(p, p->base + r->rva, r->guest) || !r->native
        || r->native > 1048576 || r->native % 8 || r->prefix > r->native || r->prefix % 4 || !r->instructions
        || r->instructions > MAX_INSTS || !r->instbytes || r->instbytes > 1048576 || r->instbytes % 8
        || r->arch > 1048576 || r->returns > MAX_INSTS || r->literals > 256 || r->relocs > 512 || r->total > left
        || r->total != pe_bytes(r))
        return 0;
    const unsigned char* data = (const unsigned char*)(r + 1) + pe_pad(r->guest);
    uint64_t* table = (void*)(data + r->native);
    const unsigned char* lengths = (const unsigned char*)(table + r->literals);
    if (!memchr(lengths, 0, r->instbytes)) return 0;
    const callret_t* cr = (const void*)(lengths + r->instbytes + pe_pad(r->arch));
    for (unsigned i = 0; i < r->returns; i++)
        if (cr[i].offs % 4 || cr[i].offs >= r->native) return 0;
    return pe_relocs(p, r, (const uint32_t*)(cr + r->returns), table, 0);
}

static int pe_decode(pe_module* p, const unsigned char* buf, size_t size)
{
    if (size < sizeof(pe_header) || size > PE_LIMIT) return -1;
    const pe_header* h = (const void*)buf;
    if (h->magic != 0x43445042 || h->version != PE_VERSION || h->bits != PE_BITS
        || h->pages != box64_pagesize || h->features != cpuext.x || h->reserved || h->used != size || !h->entries
        || h->entries > PE_SLOTS / 2 || !h->text_start || h->text_end <= h->text_start || h->image_size < h->text_end)
        goto fail;
    unsigned slots = 2;
    while (slots < h->entries * 2)
        slots *= 2;
    p->index = WinCalloc(slots, sizeof(*p->index));
    if (!p->index) goto fail;
    p->slots = slots;
    p->input = buf;
    // Validate offsets against the file's own bounds first. No image is
    // selected until the mapping has been matched against this header.
    p->image = h->image_size;
    p->first = h->text_start;
    p->last = h->text_end;
    size_t off = sizeof(*h);
    for (unsigned i = 0; i < h->entries; ++i) {
        const pe_record* r = (const void*)(buf + off);
        if (!pe_valid(p, r, size - off)) goto bad;
        unsigned pos = pe_lookup(p, r->rva);
        if (p->index[pos]) goto bad;
        p->index[pos] = off;
        off += r->total;
    }
    if (off != size) goto bad;
    return 1;
bad:
    WinFree(p->index);
    p->index = NULL;
    p->input = NULL;
fail:
    return -1;
}

static int pe_load(pe_module* p, unsigned id)
{
    if (!pe_setting(id, "IN")) return 0;
    size_t size;
    const unsigned char* buf = pe_map(id, "IN", &size);
    if (!buf) return -1;
    // The launcher already checked the HMAC. Check the exact staged bytes.
    uint64_t sha[32];
    unsigned char digest[20];
    char check[41];
    A_SHAInit(sha);
    A_SHAUpdate(sha, buf, size);
    A_SHAFinal(sha, digest);
    for (int i = 0; i < 20; ++i)
        sprintf(check + 2 * i, "%02x", (unsigned)digest[i]);
    const char* pin = pe_setting(id, "PIN");
    if (pin && !strcmp(pin, check) && pe_decode(p, buf, size) > 0) return 1;
    NtUnmapViewOfSection(NtCurrentProcess(), (void*)buf);
    return -1;
}

static int pe_bind(pe_module* p, uintptr_t base)
{
    if (!pe_image(p, base)) return 0;
    pe_header* h = p->stats;
    p->unity = BOX64ENV(unity);
    uint32_t invalid = h->invalid;
    *h = (pe_header) { .magic = 0x43445042,
        .version = PE_VERSION,
        .bits = PE_BITS,
        .pages = box64_pagesize,
        .features = cpuext.x,
        .flags = pe_options(),
        .image_size = p->image,
        .text_start = p->first,
        .text_end = p->last,
        .used = sizeof(*h),
        .base = base,
        .invalid = invalid };
    if (p->input && memcmp(p->input, h, offsetof(pe_header, used))) {
        h->invalid++;
        // In read/write mode a different profile needs a fresh generation.
        // Leave the read-only view alone and reuse only its private index.
        if (BOX64ENV(dynacache) == 1) {
            memset(p->index, 0, p->slots * sizeof(*p->index));
            p->input = NULL;
            p->writing = 1;
            return 1;
        }
        __atomic_store_n(&p->detached, 1, __ATOMIC_RELEASE);
        return 0;
    }
    return 1;
}

// The Unix helper is shared by Box64EC and WowBox64. Only slot zero is safe
// to call until the helper has acknowledged our ABI.
static NTSTATUS (WINAPI *pe_unix)(UINT64, unsigned, void*);
static UINT64 pe_host;
static unsigned pe_pid;
static pe_header pe_read_stats;

static int pe_connect(void)
{
    UNICODE_STRING name;
    HMODULE ntdll;
    RtlInitUnicodeString(&name, L"ntdll.dll");
    if (LdrGetDllHandle(NULL, 0, &name, &ntdll)) return 0;
    void** dispatch = RtlFindExportedRoutineByName(ntdll, "__wine_unix_call_dispatcher");
    if (!dispatch || !*dispatch) return 0;
    pe_unix = *dispatch;

    UINT64 result[2] = {0};
    RtlInitUnicodeString(&name, L"libwowbox64");
    // Wine MemoryWineLoadUnixLibByName.
    if (NtQueryVirtualMemory(NtCurrentProcess(), &name, (MEMORY_INFORMATION_CLASS)1002,
                             result, sizeof(result), NULL) || !result[1]) return 0;
    struct wowbox64_host_geometry probe = {.size = sizeof(probe), .version = DARWIN_CACHE_ABI};
    if (pe_unix(result[1], DARWIN_CACHE_QUERY, &probe) || !probe.native_pid) return 0;
    pe_host = result[1];
    pe_pid = probe.native_pid;
    return 1;
}

// Hash the on-disk PE files, not their ASLR-dependent in-memory bytes. All
// DOS paths are resolved by Wine. No drive mapping or ASCII conversion is needed.
static void* pe_file_view(const WCHAR* path, uint64_t* length)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    FILE_STANDARD_INFORMATION info;
    IO_STATUS_BLOCK io;
    HANDLE sec;
    NTSTATUS st = NtQueryInformationFile(f, &io, &info, sizeof(info), FileStandardInformation);
    if (!st && info.EndOfFile.QuadPart > 0 && info.EndOfFile.QuadPart <= UINT32_MAX)
        st = NtCreateSection(&sec, SECTION_MAP_READ, NULL, NULL, PAGE_READONLY, SEC_COMMIT, f);
    else st = -1;
    NtClose(f);
    if (st) return NULL;
    void* v = NULL;
    SIZE_T size = 0;
    st = NtMapViewOfSection(sec, NtCurrentProcess(), &v, 0, 0, NULL, &size, 2, 0, PAGE_READONLY);
    NtClose(sec);
    if (st) return NULL;
    if (size < (size_t)info.EndOfFile.QuadPart) {
        NtUnmapViewOfSection(NtCurrentProcess(), v);
        return NULL;
    }
    *length = info.EndOfFile.QuadPart;
    return v;
}

static int pe_start_native(uintptr_t base)
{
    extern IMAGE_DOS_HEADER __ImageBase;
    WCHAR provider[1024] = {0}, exe[2048] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    DWORD d = GetModuleFileNameW((HMODULE)&__ImageBase, provider, ARRAYSIZE(provider));
    if (!n || n >= ARRAYSIZE(exe) || !d || d >= ARRAYSIZE(provider) || !pe_connect()) return 0;
    struct darwin_cache_request req = {
        .size = sizeof(req), .version = DARWIN_CACHE_ABI, .bits = PE_BITS, .pages = box64_pagesize,
        .mode = BOX64ENV(dynacache), .path_bytes = n * sizeof(WCHAR), .path = exe
    };
    void* e = pe_file_view(exe, &req.exe_size);
    void* dll = pe_file_view(provider, &req.provider_size);
    req.exe = e;
    req.provider = dll;
    int ok = e && dll && !pe_unix(pe_host, DARWIN_CACHE_OPEN, &req);
    if (e) NtUnmapViewOfSection(NtCurrentProcess(), e);
    if (dll) NtUnmapViewOfSection(NtCurrentProcess(), dll);
    if (!ok) return 0;

    pe_module* p = &pe_modules[0];
    p->stats = &pe_read_stats;
    int loaded = req.input ? pe_decode(p, req.input, req.input_size) : 0;
    p->stats->invalid = req.rejected || loaded < 0;
    if (loaded <= 0 && req.mode == 1) {
        p->slots = PE_SLOTS;
        p->index = WinCalloc(p->slots, sizeof(*p->index));
        p->writing = p->index != NULL;
    }
    if (!pe_bind(p, base) && !p->base) return 0;
    if (p->writing) {
        req.exe = req.provider = NULL;
        if (pe_unix(pe_host, DARWIN_CACHE_PREPARE, &req) || !req.output) return 0;
        p->stats = req.output;
        *p->stats = pe_read_stats;
    }
    pe_count = 1;
    printf_log(LOG_INFO, "Darwin DynaCache start pid=%u bits=%u mode=%u pages=%u state=%s invalid=%u\n",
               pe_pid, PE_BITS, req.mode, req.pages,
               p->writing ? "record" : (pe_active(p) ? "restore" : "miss"), p->stats->invalid);
    return 1;
}

// Wine calls the post notification after stopping other threads. Never
// block on a lock whose owner may have gone away during process shutdown.
#ifdef BOX64EC
__declspec(dllexport) void WINAPI ProcessTerm(HANDLE process, BOOL after, NTSTATUS status)
#else
__declspec(dllexport) void WINAPI BTCpuProcessTerm(HANDLE process, BOOL after, NTSTATUS status)
#endif
{
    if (process || !after || status || !pe_host || !pe_count) return;
    if (mutex_trylock(&my_context->mutex_dyndump)) return;
    pe_module* p = &pe_modules[0];
    __atomic_store_n(&p->detached, 1, __ATOMIC_RELEASE);
    pe_header* h = p->stats;
    pe_header done = *h;
    UINT64 host = pe_host;
    pe_host = 0;
    mutex_unlock(&my_context->mutex_dyndump);

    int committed = 0;
    if (done.entries) {
        // Only portable header fields belong to the authenticated generation.
        memset(&h->hits, 0, sizeof(*h) - offsetof(pe_header, hits));
        struct darwin_cache_commit c = { .size = sizeof(c), .version = DARWIN_CACHE_ABI, .used = done.used };
        committed = !pe_unix(host, DARWIN_CACHE_COMMIT, &c);
    }
    printf_log(LOG_INFO, "Darwin DynaCache end pid=%u stored=%u hits=%u changed=%u misses=%u skipped=%u invalid=%u full=%u published=%u\n",
               pe_pid, done.entries, done.hits, done.changed, done.misses, done.skipped, done.invalid, done.full, committed);
}

void DarwinCacheInit(void)
{
    if (!BOX64ENV(dynacache) || !BOX64ENV(dynarec) || BOX64ENV(dynarec_dump) || box64env.dynarec_test
        || BOX64ENV(dynarec_dirty))
        return;
    uintptr_t base = *(uintptr_t*)((char*)NtCurrentTeb()->ProcessEnvironmentBlock + 0x10);
    const char* expected = pe_setting(0, "NAME");
    if (!expected) {
        if (!pe_start_native(base))
            printf_log(LOG_INFO, "Darwin DynaCache unavailable, continuing with normal JIT\n");
        return;
    }
    // A staged launch is limited to the exact image selected by the test
    // launcher. Its child processes may inherit the staging variables.
    char name[1024] = { 0 };
    DWORD n = GetModuleFileNameA(NULL, name, sizeof(name));
    if (!n || n >= sizeof(name) || strcasecmp(expected, name)) return;
    for (unsigned i = 0; i < PE_MODULES; ++i) {
        pe_module* p = &pe_modules[i];
        if (i) {
            if (!pe_setting(i, "NAME")) break;
            p->file_view = pe_map(i, "NAME", NULL);
            if (!p->file_view) continue;
        }
        p->stats = pe_map(i, "OUT", NULL);
        if (!p->stats || p->stats->magic) break;
        int loaded = pe_load(p, i);
        p->writing = loaded <= 0 && BOX64ENV(dynacache) == 1;
        if (loaded < 0) p->stats->invalid++;
        if (p->writing) {
            p->slots = PE_SLOTS;
            p->index = WinCalloc(p->slots, sizeof(*p->index));
            if (!p->index) p->writing = 0;
        }
        if (!i && !pe_bind(p, base) && !p->base) return;
        pe_count = i + 1;
        printf_log(LOG_INFO, "PE cache: %u-bit %s, slot %u\n", PE_BITS,
            p->writing ? "recording" : (pe_active(p) ? "mapped" : "miss"), i);
    }
}

// FillBlock64 runs under the dynarec lock. Resolve lazy DLLs from the actual
// MEM_IMAGE mapping without calling the Windows loader under that lock.
static pe_module* pe_select(uintptr_t addr)
{
    unsigned pending = 0;
    for (unsigned i = 0; i < pe_count; ++i) {
        pe_module* p = &pe_modules[i];
        if (!p->base) {
            pending += p->file_view != NULL;
            continue;
        }
        if (pe_range(p, addr, 1)) return pe_active(p) && p->unity == BOX64ENV(unity) ? p : NULL;
    }
    if (!pending) return NULL;
    MEMORY_BASIC_INFORMATION m;
    if (NtQueryVirtualMemory(NtCurrentProcess(), (void*)addr, MemoryBasicInformation, &m, sizeof(m), NULL)
        || m.Type != MEM_IMAGE || m.State != MEM_COMMIT || !m.AllocationBase)
        return NULL;
    for (unsigned i = 1; i < pe_count; ++i) {
        pe_module* p = &pe_modules[i];
        if (p->base || !p->file_view || NtAreMappedFilesTheSame(m.AllocationBase, p->file_view)) continue;
        if (pe_bind(p, (uintptr_t)m.AllocationBase) && pe_active(p) && pe_range(p, addr, 1)) return p;
        break;
    }
    return NULL;
}

static int pe_readable(const pe_module* p, uintptr_t addr, size_t length)
{
    MEMORY_BASIC_INFORMATION m;
    return !NtQueryVirtualMemory(NtCurrentProcess(), (void*)addr, MemoryBasicInformation, &m, sizeof(m), NULL)
        && m.Type == MEM_IMAGE && m.State == MEM_COMMIT && (uintptr_t)m.AllocationBase == p->base
        && m.Protect == PAGE_EXECUTE_READ && addr + length <= (uintptr_t)m.BaseAddress + m.RegionSize;
}

static void pe_save(pe_module* p, dynablock_t* b, uint32_t instbytes, size_t code_size)
{
    if (!pe_active(p) || p->unity != BOX64ENV(unity) || !p->writing || !b || !b->x64_size
        || b->x64_addr != (void*)b->x64_readaddr || !pe_range(p, b->x64_readaddr, b->x64_size))
        return;
    pe_header* h = p->stats;
    if (b->always_test || b->dirty || b->autocrc || b->x64_size > 65536 || b->table64size > 256 || b->relocsize > 2048
        || RelocsHaveCancel(b) || !isprotectedDB(b->x64_readaddr, b->x64_size)) {
        h->skipped++;
        return;
    }
    pe_record rec = { .rva = b->x64_readaddr - p->base,
        .guest = b->x64_size,
        .native = b->native_size,
        .prefix = b->prefixsize,
        .instructions = b->isize,
        .literals = b->table64size,
        .instbytes = instbytes,
        .arch = b->arch_size,
        .returns = b->callret_size,
        .relocs = b->relocsize / 4,
        .hash = b->hash };
    const unsigned char* terminator = memchr(b->instsize, 0, instbytes);
    if (!terminator || pe_pad(code_size) != rec.native) {
        h->skipped++;
        return;
    }
    rec.total = pe_bytes(&rec);
    if (h->entries >= p->slots / 2 || h->used < sizeof(*h) || h->used > PE_LIMIT || rec.total > PE_LIMIT - h->used) {
        p->writing = 0;
        h->full = 1;
        return;
    }
    unsigned slot = pe_lookup(p, rec.rva);
    if (p->index[slot]) return;
    pe_record* dst = (void*)((char*)h + h->used);
    memset(dst, 0, rec.total);
    *dst = rec;
    unsigned char* guest = (unsigned char*)(dst + 1);
    memcpy(guest, b->x64_addr, rec.guest);
    unsigned char* code = guest + pe_pad(rec.guest);
    memcpy(code, b->block, code_size);
    uint64_t* table = (void*)(code + rec.native);
    if (rec.literals) memcpy(table, b->table64, 8 * rec.literals);
    if (!pe_relocs(p, &rec, b->relocs, table, 1) || X31_hash_code(guest, rec.guest) != rec.hash) {
        h->skipped++;
        return;
    }
    unsigned char* lengths = (unsigned char*)(table + rec.literals);
    memcpy(lengths, b->instsize, terminator - (const unsigned char*)b->instsize + 1);
    if (rec.arch) memcpy(lengths + instbytes, b->arch, rec.arch);
    callret_t* cr = (void*)(lengths + instbytes + pe_pad(rec.arch));
    if (rec.returns) memcpy(cr, b->callrets, 4 * rec.returns);
    if (rec.relocs) memcpy(cr + rec.returns, b->relocs, 4 * rec.relocs);
    if (!pe_valid(p, dst, rec.total)) {
        h->skipped++;
        return;
    }
    p->index[slot] = h->used;
    h->used += rec.total;
    h->entries++;
}

static dynablock_t* pe_restore(pe_module* p, uintptr_t addr)
{
    if (!p->input) return NULL;
    uint32_t offset = p->index[pe_lookup(p, addr - p->base)];
    if (!offset) {
        p->stats->misses++;
        return NULL;
    }
    const pe_record* r = (const void*)(p->input + offset);
    const unsigned char* guest = (const unsigned char*)(r + 1);
    if (!pe_readable(p, addr, r->guest)) {
        p->stats->skipped++;
        return NULL;
    }
#ifdef BOX64EC
    uint32_t generation = getUnprotectGeneration();
#endif
    // FillBlock64 has already protected the first page.
    if ((addr & (box64_pagesize - 1)) + r->guest > box64_pagesize) protectDB(addr, r->guest);
    if (!isprotectedDB(addr, r->guest) || memcmp(guest, (void*)addr, r->guest)
        || X31_hash_code((void*)addr, r->guest) != r->hash) {
        p->stats->changed++;
        return NULL;
    }
    const unsigned char* code = guest + pe_pad(r->guest);
    size_t body = r->native + 8 * r->literals;
    const unsigned char* metadata = code + body;
    size_t extras = r->instbytes + pe_pad(r->arch) + 4 * r->returns;
    size_t sz = sizeof(void*) + body + JMPNEXT_SIZE + pe_pad(extras) + sizeof(dynablock_t);
    unsigned char* raw = (void*)AllocDynarecMap(addr, sz, 1);
    if (!raw) return NULL;
    unsigned char* out = raw + sizeof(void*);
    unsigned char* next = out + body;
    unsigned char* inst = next + JMPNEXT_SIZE;
    dynablock_t* b = (void*)(inst + pe_pad(extras));
    memset(b, 0, sizeof(*b));
    b->actual_block = raw;
    b->block = out;
    b->size = sz;
    b->x64_addr = (void*)addr;
    b->x64_readaddr = addr;
    b->x64_size = r->guest;
    b->hash = r->hash;
    b->native_size = r->native;
    b->prefixsize = r->prefix;
    b->isize = r->instructions;
    b->is32bits = PE_BITS == 32;
    b->table64 = out + r->native;
    b->table64size = r->literals;
    b->jmpnext = next + sizeof(void*);
    b->instsize = (void*)inst;
    b->arch_size = r->arch;
    b->arch = r->arch ? inst + r->instbytes : NULL;
    b->callrets = (void*)(inst + r->instbytes + pe_pad(r->arch));
    b->callret_size = r->returns;
    // ApplyRelocs reads the descriptors but only writes into the new literal table.
    b->relocs = (void*)(metadata + extras);
    b->relocsize = 4 * r->relocs;
    *(dynablock_t**)raw = b;
    *(dynablock_t**)next = b;
    memcpy(out, code, body);
    memcpy(inst, metadata, extras);
    if (ApplyRelocs(b, 0, p->base, p->base) || b->dirty || !pe_active(p) || p->unity != BOX64ENV(unity)
        || !isprotectedDB(addr, r->guest)
#ifdef BOX64EC
        || generation != getUnprotectGeneration()
#endif
        || memcmp(guest, (void*)addr, r->guest)) {
        FreeDynarecMap((uintptr_t)raw);
        p->stats->invalid++;
        return NULL;
    }
    b->relocs = NULL;
    b->relocsize = 0;
    *(void**)(next + JMPNEXT_SIZE - sizeof(void*)) = native_next;
    CreateJmpNext(b->jmpnext, next + JMPNEXT_SIZE - sizeof(void*));
    ClearCache(out, body + JMPNEXT_SIZE);
    p->stats->hits++;
    return b;
}
