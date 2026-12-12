#include <stdint.h>
#include <stdio.h>

#if defined(__x86_64__)
#define LOAD_TARGET "leaq 2f(%%rip), %%rcx\n\t"
#define CALL_TARGET "call *%%rcx\n\t"
#else
#define LOAD_TARGET "movl $2f, %%ecx\n\t"
#define CALL_TARGET "call *%%ecx\n\t"
#endif
#define OUTPUT_FLAGS "pushf\n\tpop %[flags]\n\t"
#define DIRECT_CALL "call 2f\n\t"
#define PRESERVE_FLAGS "2: ret\n\t3:"
#define SET_FLAGS "movb %b[input], %%al\n\taddb $1, %%al\n\t"

static __attribute__((noinline)) uintptr_t direct_preserve(unsigned input)
{
    uintptr_t flags;
    __asm__ volatile(SET_FLAGS DIRECT_CALL OUTPUT_FLAGS "jmp 3f\n\t" PRESERVE_FLAGS
                     : [flags] "=r"(flags) : [input] "q"(input) : "ax", "cc", "memory");
    return flags;
}

static __attribute__((noinline)) uintptr_t indirect_preserve(unsigned input)
{
    uintptr_t flags;
    __asm__ volatile(LOAD_TARGET SET_FLAGS CALL_TARGET OUTPUT_FLAGS "jmp 3f\n\t" PRESERVE_FLAGS
                     : [flags] "=r"(flags) : [input] "q"(input) : "ax", "cx", "cc", "memory");
    return flags;
}

static __attribute__((noinline)) uintptr_t callee_sets(unsigned input)
{
    uintptr_t flags;
    __asm__ volatile(DIRECT_CALL OUTPUT_FLAGS "jmp 3f\n\t2: " SET_FLAGS "ret\n\t3:"
                     : [flags] "=r"(flags) : [input] "q"(input) : "ax", "cc", "memory");
    return flags;
}

static unsigned expect(unsigned input)
{
    const unsigned result = (input + 1) & 255;
    return (input == 255) | ((!__builtin_parity(result)) << 2) |
           (((input & 15) == 15) << 4) | ((result == 0) << 6) |
           (result & 128) | ((input == 127) << 11);
}

int main(void)
{
    const unsigned mask = 0x8d5;
    const struct { const char *name; uintptr_t (*run)(unsigned); } cases[] = {
        { "direct_preserve", direct_preserve },
        { "indirect_preserve", indirect_preserve },
        { "callee_sets", callee_sets },
    };
    unsigned total = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        unsigned mismatches = 0;
        for (unsigned input = 0; input < 256; ++input) {
            unsigned actual = cases[i].run(input) & mask;
            unsigned expected = expect(input);
            if (actual != expected) {
                if (mismatches == 0)
                    printf("FIRST_MISMATCH %s input=%u actual=%03x expected=%03x\n",
                           cases[i].name, input, actual, expected);
                ++mismatches;
            }
        }
        total += mismatches;
        printf("FLAGS %s n=256 mismatches=%u\n", cases[i].name, mismatches);
    }
    printf("FLAGS_DONE n=768 mismatches=%u\n", total);
    return total ? 2 : 0;
}
