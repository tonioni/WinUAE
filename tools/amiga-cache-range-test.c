/* Guest regression for 68040/68060 combined instruction/data cache flushes.
 * Build: m68k-amigaos-gcc -m68040 -O2 -o Cache-Range-Test amiga-cache-range-test.c
 * Run from an Amiga shell with instruction/data caches enabled and Fast RAM.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <stdint.h>
#include <stdio.h>

static void set_code(void *address, int value)
{
    volatile uint16_t *code = address;
    code[0] = 0x7000 | value; /* moveq #value,d0 */
    code[1] = 0x4e75;         /* rts */
}

static int check_code(void *address, int expected, const char *operation)
{
    int (*code)(void) = (int (*)(void))address;
    int actual = code();
    if (actual == expected)
        return 1;
    printf("%s: expected %d, got %d\n", operation, expected, actual);
    return 0;
}

static void push_both_line(void *address)
{
    APTR stack = SuperState();
    __asm__ volatile ("cpushl %%bc,(%0)" :: "a"(address) : "memory");
    if (stack)
        UserState(stack);
}

static void push_both_page(void *address)
{
    APTR stack = SuperState();
    __asm__ volatile ("cpushp %%bc,(%0)" :: "a"(address) : "memory");
    if (stack)
        UserState(stack);
}

static void push_data_invalidate_both(void *address)
{
    APTR stack = SuperState();
    __asm__ volatile ("cpushl %%dc,(%0)\n\tcinvl %%bc,(%0)" :: "a"(address) : "memory");
    if (stack)
        UserState(stack);
}

int main(void)
{
    const ULONG enabled = CACRF_EnableI | CACRF_EnableD;
    if ((CacheControl(0, 0) & enabled) != enabled) {
        puts("Enable both instruction and data caches before running this test");
        return 1;
    }
    enum { page_size = 8192, allocation_size = 2 * page_size };
    unsigned char *allocation = AllocMem(allocation_size, MEMF_FAST | MEMF_PUBLIC | MEMF_CLEAR);
    if (!allocation) {
        puts("Fast RAM allocation failed");
        return 1;
    }
    unsigned char *page = (unsigned char *)(((uintptr_t)allocation + page_size - 1) & ~(uintptr_t)(page_size - 1));
    void *first = page + 0x100;
    void *second = page + 0x200;
    int ok = 1;

    set_code(first, 1);
    set_code(second, 2);
    CacheClearU();
    ok &= check_code(first, 1, "initial first line");
    ok &= check_code(second, 2, "initial second line");

    set_code(first, 3);
    push_both_line(first);
    ok &= check_code(first, 3, "CPUSHL both caches");

    set_code(first, 4);
    set_code(second, 5);
    push_both_page(first);
    ok &= check_code(first, 4, "CPUSHP first line");
    ok &= check_code(second, 5, "CPUSHP second line");

    set_code(first, 6);
    push_data_invalidate_both(first);
    ok &= check_code(first, 6, "CINVL both caches");

    for (int i = 0; i < 8; i++) {
        void *code = page + 0x400 + i * 0x200;
        set_code(code, i + 16);
    }
    CacheClearU();
    for (int i = 0; i < 8; i++)
        ok &= check_code(page + 0x400 + i * 0x200, i + 16, "initial range line");
    for (int i = 0; i < 8; i++) {
        void *code = page + 0x400 + i * 0x200;
        set_code(code, i + 32);
        CacheClearE(code, 4, CACRF_ClearI | CACRF_ClearD);
        ok &= check_code(code, i + 32, "CacheClearE both caches");
    }
    CacheClearU();
    FreeMem(allocation, allocation_size);
    if (ok)
        puts("Combined line, page and Exec range cache flush checks passed");
    return ok ? 0 : 2;
}
