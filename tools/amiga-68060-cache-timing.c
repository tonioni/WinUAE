/* Guest timing probe for the non-MMU 68040/68060 interpreter's cache-only estimate.
 * Build: m68k-amigaos-gcc -m68040 -O2 -o Cache-Timing amiga-68060-cache-timing.c
 * Run with both caches enabled. Report timer.device EClock ticks; interrupt
 * and timer-call overhead can add a small amount to the measured interval.
 * In CPU cycle-exact mode, compare 25 and 50 MHz on the same CPU.
 * The million-instruction cache-only loop should take about 40 and 20 ms.
 * On PAL, multiplier 8 and 28375160 Hz should give similar cache-only times.
 * These estimates check clock scaling only. The DIVU loop also exercises
 * explicit instruction charges, which use the core's integer cycle unit.
 */
#include <exec/types.h>
#include <exec/io.h>
#include <exec/execbase.h>
#include <devices/timer.h>
#include <clib/alib_protos.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <stdio.h>

struct Device *TimerBase;

static void cache_only_loop(void)
{
    __asm__ volatile (
        "move.l #99999,%%d1\n\t"
        "moveq #0,%%d0\n\t"
        "1: addq.l #1,%%d0\n\taddq.l #1,%%d0\n\t"
        "addq.l #1,%%d0\n\taddq.l #1,%%d0\n\t"
        "addq.l #1,%%d0\n\taddq.l #1,%%d0\n\t"
        "addq.l #1,%%d0\n\taddq.l #1,%%d0\n\t"
        "subq.l #1,%%d1\n\tbpl.s 1b"
        ::: "d0", "d1", "cc");
}

static void charged_loop(void)
{
    /* The current generated 68060 core explicitly charges five CPU cycles
       for each DIVU.W, even when the operand and instruction are cached. */
    __asm__ volatile (
        "move.l #99999,%%d1\n\t"
        "moveq #15,%%d0\n\tmoveq #1,%%d2\n\t"
        "1: divu.w %%d2,%%d0\n\tdivu.w %%d2,%%d0\n\t"
        "divu.w %%d2,%%d0\n\tdivu.w %%d2,%%d0\n\t"
        "divu.w %%d2,%%d0\n\tdivu.w %%d2,%%d0\n\t"
        "divu.w %%d2,%%d0\n\tdivu.w %%d2,%%d0\n\t"
        "subq.l #1,%%d1\n\tbpl.s 1b"
        ::: "d0", "d1", "d2", "cc");
}

static void measure(const char *name, void (*loop)(void))
{
    for (int i = 0; i < 3; i++) {
        struct EClockVal start, end;
        loop();
        unsigned long hz = ReadEClock(&start);
        loop();
        ReadEClock(&end);
        printf("%s: %lu EClock ticks at %lu Hz\n", name,
               (unsigned long)(end.ev_lo - start.ev_lo), hz);
    }
}

int main(void)
{
    const ULONG enabled = CACRF_EnableI | CACRF_EnableD;
    if ((CacheControl(0, 0) & enabled) != enabled) {
        puts("Enable both caches before running this test");
        return 1;
    }
    struct MsgPort *port = CreateMsgPort();
    if (!port)
        return 2;
    struct timerequest *request = (struct timerequest *)CreateIORequest(port, sizeof(*request));
    if (!request) {
        DeleteMsgPort(port);
        return 2;
    }
    if (OpenDevice(TIMERNAME, UNIT_ECLOCK, (struct IORequest *)request, 0)) {
        DeleteIORequest(request);
        DeleteMsgPort(port);
        return 3;
    }
    TimerBase = request->tr_node.io_Device;
    measure("cache-only loop", cache_only_loop);
    measure("explicitly charged loop", charged_loop);
    CloseDevice((struct IORequest *)request);
    DeleteIORequest(request);
    DeleteMsgPort(port);
    return 0;
}
