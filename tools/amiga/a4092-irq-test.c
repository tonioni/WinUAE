/* Run on the disposable boot disk created by unix-smoke-a4092-boot.py. */
#include <exec/io.h>
#include <libraries/configvars.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include <stdio.h>
#include <string.h>

struct ExpansionBase *ExpansionBase;
extern ULONG read_vbr(void);
extern void count_irq(void);

volatile ULONG irq_count;
volatile UWORD frame_vector;
APTR chain_handler;

__asm__ (
	"_read_vbr: movec vbr,d0\n"
	" rte\n"
	"_count_irq: addq.l #1,_irq_count\n"
	" move.w 6(sp),_frame_vector\n"
	" move.l _chain_handler,-(sp)\n"
	" rts\n"
);

static int read_sector(struct IOStdReq *io)
{
	UBYTE data[512];
	io->io_Command = CMD_READ;
	io->io_Offset = 0;
	io->io_Data = data;
	io->io_Length = sizeof data;
	return !DoIO((struct IORequest *)io) && io->io_Actual == sizeof data;
}

static int test_irq(volatile UBYTE *base, struct IOStdReq *io, int quick)
{
	volatile UBYTE *assign = base + 0x880003;
	volatile UBYTE *disarm = base + 0x8a0003;
	UBYTE initial = *assign;
	APTR *vectors = (APTR *)Supervisor(read_vbr);
	if (quick ? initial < 64 : initial != 24) {
		printf("Unexpected boot vector %u\n", initial);
		return 0;
	}

	/* The test owns this guest. While hooked, chain every interrupt to
	   the handler the guest would have used (including the normal PORTS ISR). */
	UBYTE vector = quick ? initial : 0xe1;
	Disable();
	APTR original = vectors[vector];
	chain_handler = quick ? original : vectors[26];
	vectors[vector] = count_irq;
	*assign = vector;
	Enable();
	int ok = *disarm == vector && read_sector(io) && irq_count &&
		(frame_vector & 0xfff) == vector * 4;
	printf("vector %u: %lu calls, frame offset %u\n",
		vector, irq_count, frame_vector & 0xfff);
	if (!quick) {
		/* Keep the byte latched while returning to the level-2 autovector. */
		*disarm = vector;
		ULONG before = irq_count;
		ok = ok && *assign == vector && read_sector(io) && irq_count == before;
		printf("disarmed vector %u: %lu additional calls\n", *assign, irq_count - before);
	}
	Disable();
	if (!quick)
		*disarm = initial;
	vectors[vector] = original;
	Enable();
	return ok;
}

int main(int argc, char **argv)
{
	int ok = 0;
	ExpansionBase = (struct ExpansionBase *)OpenLibrary("expansion.library", 37);
	if (!ExpansionBase)
		return 10;
	struct ConfigDev *cd = FindConfigDev(NULL, 0xc0de, 1);
	struct MsgPort *port = CreateMsgPort();
	if (cd && port) {
		struct IOStdReq *io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io));
		if (io) {
			if (!OpenDevice("a4092.device", 0, (struct IORequest *)io, 0)) {
				ok = test_irq(cd->cd_BoardAddr, io, argc == 2 && !strcmp(argv[1], "quick"));
				CloseDevice((struct IORequest *)io);
			}
			DeleteIORequest((struct IORequest *)io);
		}
	}
	if (port)
		DeleteMsgPort(port);
	CloseLibrary((struct Library *)ExpansionBase);
	return ok ? 0 : 10;
}
