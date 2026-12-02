/*
* UAE - The Un*x Amiga Emulator
*
* bsdsocket.library emulation - Win32 OS-dependent part
*
* Copyright 1997,98 Mathias Ortmann
* Copyright 1999,2000 Brian King
*
* GNU Public License
*
*/
#include <winsock2.h>
#include <Ws2tcpip.h>

#include "sysconfig.h"
#include "sysdeps.h"

#if defined(BSDSOCKET)

#include "resource.h"

#include <process.h>
#include <vector>
#include <map>
#include <cstddef>
#include <iphlpapi.h>

#include "options.h"
#include "memory.h"
#include "autoconf.h"
#include "traps.h"
#include "bsdsocket.h"
#include "bsdsocket_results.h"
#include "bsdsocket_netdb.h"
#include "bsdsocket_host.h"
#include "bsdsocket_wait.h"

#include "threaddep/thread.h"
#include "registry.h"
#include "native2amiga.h"
#include "win32gui.h"
#include "win32.h"

struct bsdsock_host_data {
	unsigned int *messages;
};

/* Winsock retains terminal TCP errors even after SO_ERROR is read. BSD
 * consumes them. Keep this separate from asynchronous event delivery. */
static std::map<SOCKET, int> reported_stream_errors;

static void forget_windows_socket_error(SOCKET s)
{
	bsdsock_guard guard;
	reported_stream_errors.erase(s);
	bsdsock_forget_socket_error(s);
}

int rawsockets = 0;
static int hWndSelector = 0; /* Set this to zero to get hSockWnd */
static HWND hAmigaSockWnd;

struct threadargs {
	struct socketbase *sb;
	uae_u32 args1;
	uae_u32 args2;
	int args3;
	long args4;
	uae_char buf[MAXGETHOSTSTRUCT];
	int wscnt;
};

#define MAX_GET_THREADS 64

struct bsdsockdata {
	HWND hSockWnd;
	HANDLE hSockThread;
	HANDLE hSockReq;
	HANDLE hSockReqHandled;
	CRITICAL_SECTION SockThreadCS;
	unsigned int threadid;
	WSADATA wsbData;

	volatile HANDLE hGetThreads[MAX_GET_THREADS];
	volatile struct threadargs *threadGetargs[MAX_GET_THREADS];
	volatile int threadGetargs_inuse[MAX_GET_THREADS];
	volatile HANDLE hGetEvents[MAX_GET_THREADS];
	volatile HANDLE hGetEvents2[MAX_GET_THREADS];


	struct socketbase *asyncsb[MAXPENDINGASYNC];
	SOCKET asyncsock[MAXPENDINGASYNC];
	uae_u32 asyncsd[MAXPENDINGASYNC];
	int asyncindex;
};

static struct bsdsockdata *bsd;
static int threadindextable[MAX_GET_THREADS];

static unsigned int __stdcall sock_thread(void *);

#define THREAD(func,arg) (HANDLE)_beginthreadex(NULL, 0, func, arg, 0, &bsd->threadid)
#define THREADEND(result) _endthreadex(result)

#define SETERRNO bsdsocklib_seterrno(ctx, sb, WSAGetLastError() - WSABASEERR)
#define SETHERRNO bsdsocklib_setherrno(ctx, sb, WSAGetLastError() - WSABASEERR)
#define WAITSIGNAL waitsig(ctx, sb)

#define SETSIGNAL addtosigqueue(sb,0)
#define CANCELSIGNAL cancelsig(ctx, sb)

#define FIOSETOWN _IOW('f', 124, long)   /* set owner (struct Task *) */
#define FIOGETOWN _IOR('f', 123, long)   /* get owner (struct Task *) */

#define _IOWR(x,y,t)     (IOC_OUT|IOC_IN|(((long)(t)&IOCPARM_MASK)<<16)|((x)<<8)|(y))

#define SIOCGIFADDR		_IOWR('i', 33, 16)		/* get ifnet address */
#define SIOCGIFFLAGS	_IOWR('i', 17, 32)		/* get ifnet flags */
#define SIOCGIFBRDADDR	_IOWR('i', 35, 16)		/* get broadcast addr */
#define SIOCGIFCONF		_IOWR('i', 36, 8)		/* get ifnet list */
#define SIOCGIFNETMASK	_IOWR('i', 37, 16)		/* get net addr mask */
#define SIOCGIFMETRIC	_IOWR('i', 23, 32)		/* get IF metric */
#define SIOCGIFMTU		_IOWR('i', 51, 32)		/* get IF mtu */
#define SIOCGIFPHYS		_IOWR('i', 53, 32)		/* get IF wire */

#define BEGINBLOCKING if (sb->ftable[sd - 1] & SF_BLOCKING) sb->ftable[sd - 1] |= SF_BLOCKINGINPROGRESS
#define ENDBLOCKING sb->ftable[sd - 1] &= ~SF_BLOCKINGINPROGRESS

static LRESULT CALLBACK SocketWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

#define PREPARE_THREAD EnterCriticalSection(&bsd->SockThreadCS)
#define TRIGGER_THREAD { SetEvent(bsd->hSockReq); WaitForSingleObject(bsd->hSockReqHandled, INFINITE); LeaveCriticalSection(&bsd->SockThreadCS); }

#define SOCKVER_MAJOR 2
#define SOCKVER_MINOR 2

#define SF_RAW_RAW		0x10000000
#define SF_RAW_UDP		0x08000000
#define SF_RAW_RUDP		0x04000000
#define SF_RAW_RICMP	0x02000000
#define SF_RAW_HDR		0x01000000

#if 0
typedef	struct ip_option_information {
	u_char Ttl;		/* Time To Live (used for traceroute) */
	u_char Tos; 	/* Type Of Service (usually 0) */
	u_char Flags; 	/* IP header flags (usually 0) */
	u_char OptionsSize; /* Size of options data (usually 0, max 40) */
	u_char FAR *OptionsData;   /* Options data buffer */
} IPINFO, *PIPINFO, FAR *LPIPINFO;
#endif

static void bsdsetpriority (HANDLE thread)
{
	int pri = THREAD_PRIORITY_NORMAL;
	SetThreadPriority(thread, pri);
}

static int mySockStartup(void)
{
	int result = 0, i;
	SOCKET dummy;
	DWORD lasterror;
	TCHAR *ss;

	if (!bsd) {
		bsd = xcalloc (struct bsdsockdata, 1);
		if (!bsd) {
			return 0;
		}
		for (i = 0; i < MAX_GET_THREADS; i++)
			threadindextable[i] = i;
	}
	if (WSAStartup (MAKEWORD (SOCKVER_MAJOR, SOCKVER_MINOR), &bsd->wsbData)) {
		lasterror = WSAGetLastError();
		if(lasterror == WSAVERNOTSUPPORTED) {
			TCHAR szMessage[MAX_DPATH];
			WIN32GUI_LoadUIString(IDS_WSOCK2NEEDED, szMessage, MAX_DPATH);
			gui_message(szMessage);
		} else
			write_log (_T("BSDSOCK: ERROR - Unable to initialize Windows socket layer! Error code: %d\n"), lasterror);
		return 0;
	}

	ss = au (bsd->wsbData.szDescription);
	write_log (_T("BSDSOCK: using %s\n"), ss);
	xfree (ss);
	// make sure WSP/NSPStartup gets called from within the regular stack
	// (Windows 95/98 need this)
	if((dummy = socket(AF_INET,SOCK_STREAM,IPPROTO_TCP)) != INVALID_SOCKET)  {
		closesocket(dummy);
		result = 1;
	} else {
		write_log (_T("BSDSOCK: ERROR - WSPStartup/NSPStartup failed! Error code: %d\n"),
			WSAGetLastError());
		result = 0;
	}

	return result;
}

int init_socket_layer (void)
{
	int result = 0;

	if (bsd)
		return -1;
	deinit_socket_layer ();
	if (currprefs.socket_emu) {
		if((result = mySockStartup())) {
			if (!bsd)
				return 0;
			if(bsd->hSockThread == NULL) {
				WNDCLASS wc;    // Set up an invisible window and dummy wndproc

				InitializeCriticalSection(&bsd->SockThreadCS);
				bsd->hSockReq = CreateEvent(NULL, FALSE, FALSE, NULL);
				bsd->hSockReqHandled = CreateEvent(NULL, FALSE, FALSE, NULL);

				wc.style = CS_BYTEALIGNCLIENT | CS_BYTEALIGNWINDOW;
				wc.lpfnWndProc = SocketWindowProc;
				wc.cbClsExtra = 0;
				wc.cbWndExtra = 0;
				wc.hInstance = hInst;
				wc.hIcon = LoadIcon (GetModuleHandle (NULL), MAKEINTRESOURCE (IDI_APPICON));
				wc.hCursor = LoadCursor (NULL, IDC_ARROW);
				wc.hbrBackground = (HBRUSH)GetStockObject (BLACK_BRUSH);
				wc.lpszMenuName = 0;
				wc.lpszClassName = _T("SocketFun");
				RegisterClass(&wc);
				bsd->hSockWnd = CreateWindowEx (0,
					_T("SocketFun"), _T("WinUAE Socket Window"),
					WS_POPUP,
					0, 0,
					1, 1,
					NULL, NULL, 0, NULL);
				bsd->hSockThread = THREAD(sock_thread, NULL);
				if (!bsd->hSockWnd) {
					write_log (_T("bsdsocket initialization failed\n"));
					deinit_socket_layer();
					return 0;
				}
			}
		}
	}
	return result;
}

static void close_selectget_threads(void)
{
	int i;

	for (i = 0; i < MAX_GET_THREADS; i++) {
		if (bsd->hGetThreads[i]) {
			HANDLE h = bsd->hGetThreads[i];
			bsd->hGetThreads[i] = NULL;
			CloseHandle (h);
		}
		if (bsd->hGetEvents[i]) {
			CloseHandle (bsd->hGetEvents[i]);
			bsd->hGetEvents[i] = NULL;
		}
		if (bsd->hGetEvents2[i]) {
			CloseHandle (bsd->hGetEvents2[i]);
			bsd->hGetEvents2[i] = NULL;
		}
		bsd->threadGetargs_inuse[i] = 0;
	}

}

void deinit_socket_layer(void)
{
	if (!bsd)
		return;
	if(bsd->hSockThread) {
		HANDLE t = bsd->hSockThread;
		DeleteCriticalSection(&bsd->SockThreadCS);
		bsd->hSockThread = NULL;
		SetEvent (bsd->hSockReq);
		WaitForSingleObject(t, INFINITE);
		CloseHandle(t);
		CloseHandle(bsd->hSockReq);
		CloseHandle(bsd->hSockReqHandled);
		bsd->hSockReq = NULL;
		bsd->hSockThread = NULL;
		bsd->hSockReqHandled = NULL;
		DestroyWindow (bsd->hSockWnd);
		bsd->hSockWnd = NULL;
		UnregisterClass (_T("SocketFun"), hInst);
	}
	close_selectget_threads ();
	WSACleanup();
	xfree (bsd);
	bsd = NULL;
}

#ifdef BSDSOCKET

// Asynchronous completion notification

// We use window messages posted to hAmigaWnd in the range from 0xb000 to 0xb000+MAXPENDINGASYNC*2
// Socket events cause even-numbered messages, task events odd-numbered messages
// Message IDs are allocated on a round-robin basis and deallocated by the main thread.

// WinSock tends to choke on WSAAsyncCancelMessage(s,w,m,0,0) called too often with an event pending

// @@@ Enabling all socket event messages for every socket by default and basing things on that would
// be cleaner (and allow us to write a select() emulation that doesn't need to be kludge-aborted).
// However, the latency of the message queue is too high for that at the moment (setting up a dummy
// window from a separate thread would fix that).

// Blocking sockets with asynchronous event notification are currently not safe to use.

bool host_sbresize(SB, int size)
{
	unsigned int *messages = xcalloc(unsigned int, size);
	if (!messages)
		return false;
	if (sb->host->messages)
		memcpy(messages, sb->host->messages, sb->dtablesize * sizeof(*messages));
	xfree(sb->host->messages);
	sb->host->messages = messages;
	return true;
}

int host_sbinit(TrapContext *ctx, SB)
{
	sb->host = xcalloc(bsdsock_host_data, 1);
	if (!sb->host)
		return 0;
	if (!host_sbresize(sb, sb->dtablesize)) {
		xfree(sb->host);
		sb->host = NULL;
		return 0;
	}
	return 1;
}

void host_closesocketquick(SOCKET s)
{
	forget_windows_socket_error(s);
	BOOL b = 1;

	if(s) {
		setsockopt(s, SOL_SOCKET, SO_DONTLINGER, (uae_char*)&b, sizeof(b));
		shutdown(s, 1);
		closesocket(s);
	}
}

void host_sbcleanup(SB)
{
	int i;

	if (!sb) {
		close_selectget_threads ();
		return;
	}
	bsdsock_guard guard;

	for (i = 0; i < MAXPENDINGASYNC; i++) {
		if (bsd->asyncsb[i] == sb)
			bsd->asyncsb[i] = NULL;
	}

	xfree(sb->host->messages);
	xfree(sb->host);
	sb->host = NULL;

}

void host_sbreset(void)
{
	int i;
	for (i = 0; i < MAXPENDINGASYNC; i++) {
		bsd->asyncsb[i] = 0;
		bsd->asyncsock[i] = 0;
		bsd->asyncsd[i] = 0;
	}
}

static void sockmsg(unsigned int msg, WPARAM wParam, LPARAM lParam)
{
	bsdsock_guard guard;
	SB;
	unsigned int index;
	int sdi;
	TrapContext *ctx = NULL;

	index = (msg - 0xb000) / 2;
	sb = bsd->asyncsb[index];

	if (!(msg & 1))
	{
		// is this one really for us?
		if ((SOCKET)wParam != bsd->asyncsock[index])
		{
			// cancel socket event
			WSAAsyncSelect((SOCKET)wParam, hWndSelector ? hAmigaSockWnd : bsd->hSockWnd, 0, 0);
			BSDTRACE((_T("unknown sockmsg %d\n"), index));
			return;
		}

		sdi = bsd->asyncsd[index] - 1;

		// asynchronous socket event?
		if (sb && sdi >= 0 && sdi < sb->dtablesize && sb->host->messages[sdi])
		{
			long wsbevents = WSAGETSELECTEVENT(lParam);
			int fmask = 0;

			// regular socket event?
			if (wsbevents & FD_READ) fmask = REP_READ;
			else if (wsbevents & FD_WRITE) fmask = REP_WRITE;
			else if (wsbevents & FD_OOB) fmask = REP_OOB;
			else if (wsbevents & FD_ACCEPT) fmask = REP_ACCEPT;
			else if (wsbevents & FD_CONNECT) fmask = REP_CONNECT;
			else if (wsbevents & FD_CLOSE) fmask = REP_CLOSE;

			// error?
			if (WSAGETSELECTERROR(lParam)) {
				fmask |= REP_ERROR;
				int error = WSAGETSELECTERROR(lParam);
				auto reported = reported_stream_errors.find((SOCKET)wParam);
				if (reported == reported_stream_errors.end() || reported->second != error)
					bsdsock_save_socket_error((SOCKET)wParam, error - WSABASEERR);
			}

			bsdsock_post_event(sb, sdi, fmask);
			return;
		}
	}

	locksigqueue();

	if (sb != NULL) {

		bsd->asyncsb[index] = NULL;

		if (WSAGETASYNCERROR(lParam)) {
			bsdsocklib_seterrno(NULL, sb, WSAGETASYNCERROR(lParam) - WSABASEERR);
			if (sb->sb_errno >= 1001 && sb->sb_errno <= 1005) {
				TrapContext *ctx = alloc_host_thread_trap_context();
				bsdsocklib_setherrno(ctx, sb, sb->sb_errno - 1000);
				free_host_trap_context(ctx);
			} else if (sb->sb_errno == 55) { // ENOBUFS
				write_log (_T("BSDSOCK: ERROR - Buffer overflow - %d bytes requested\n"),
					WSAGETASYNCBUFLEN(lParam));
			}
		} else {

			TrapContext *ctx = alloc_host_thread_trap_context();
			bsdsocklib_seterrno(ctx, sb,0);
			free_host_trap_context(ctx);
		}

		SETSIGNAL;
	}

	unlocksigqueue();
}

static unsigned	int allocasyncmsg(TrapContext *ctx, SB,uae_u32 sd,SOCKET s)
{
	int i;

	locksigqueue();
	for (i = bsd->asyncindex + 1; i != bsd->asyncindex; i++) {
		if (i >= MAXPENDINGASYNC)
			i = 0;
		if (!bsd->asyncsb[i]) {
			bsd->asyncsb[i] = sb;
			if (++bsd->asyncindex >= MAXPENDINGASYNC)
				bsd->asyncindex = 0;
			if (s == INVALID_SOCKET) {
				unlocksigqueue();
				return i * 2 + 0xb001;
			} else {
				bsd->asyncsd[i] = sd;
				bsd->asyncsock[i] = s;
				unlocksigqueue();
				return i * 2 + 0xb000;
			}
		}
	}
	unlocksigqueue();

	bsdsocklib_seterrno(ctx, sb, 12); // ENOMEM
	write_log (_T("BSDSOCK: ERROR - Async operation completion table overflow\n"));

	return 0;
}

static void cancelasyncmsg(TrapContext *ctx, unsigned int wMsg)
{
	SB;

	wMsg = (wMsg-0xb000) / 2;

	sb = bsd->asyncsb[wMsg];

	if (sb != NULL) {
		bsd->asyncsb[wMsg] = NULL;
		CANCELSIGNAL;
	}
}

void sockabort(SB)
{
	locksigqueue();

	unlocksigqueue();
}

static void setWSAAsyncSelect(SB, uae_u32 sd, SOCKET s, long lEvent )
{
	if (sb->host->messages[sd - 1]) {
		long wsbevents = 0;
		long eventflags;
		int i;
		locksigqueue();


		eventflags = sb->ftable[sd - 1]  & REP_ALL;

		if (eventflags & REP_ACCEPT)
			wsbevents |= FD_ACCEPT;
		if (eventflags & REP_CONNECT)
			wsbevents |= FD_CONNECT;
		if (eventflags & REP_OOB)
			wsbevents |= FD_OOB;
		if (eventflags & REP_READ)
			wsbevents |= FD_READ;
		if (eventflags & REP_WRITE)
			wsbevents |= FD_WRITE;
		if (eventflags & REP_CLOSE)
			wsbevents |= FD_CLOSE;
		wsbevents |= lEvent;
		i = (sb->host->messages[sd - 1] - 0xb000) / 2;
		bsd->asyncsb[i] = sb;
		bsd->asyncsd[i] = sd;
		bsd->asyncsock[i] = s;
		WSAAsyncSelect(s, hWndSelector ? hAmigaSockWnd : bsd->hSockWnd, sb->host->messages[sd - 1], wsbevents);

		unlocksigqueue();
	}
}

// address cleaning
static void prephostaddr(SOCKADDR_IN *addr)
{
	addr->sin_family = AF_INET;
}

static void prepamigaaddr(struct sockaddr *realpt, int len)
{
	// little endian address family value to the byte sin_family member
	((uae_u8*)realpt)[1] = *((uae_u8*)realpt);

	// set size of address
	*((uae_u8*)realpt) = len;
}


int host_socket(TrapContext *ctx, SB, int af, int type, int protocol)
{
	int sd;
	SOCKET s;
	unsigned long nonblocking = 1;
	int faketype;

	BSDTRACE((_T("socket(%s,%s,%d) -> "),
		af == AF_INET ? _T("AF_INET") : _T("AF_other"),
		type == SOCK_STREAM ? _T("SOCK_STREAM") : type == SOCK_DGRAM ? _T("SOCK_DGRAM ") : _T("SOCK_RAW"),protocol));

	faketype = type;
	if (protocol == IPPROTO_UDP && type == SOCK_RAW && !rawsockets)
		faketype = SOCK_DGRAM;

	if ((s = socket(af,faketype,protocol)) == INVALID_SOCKET) {
		SETERRNO;
		BSDTRACE((_T("failed (%d)\n"),sb->sb_errno));
		return -1;
	} else {
		sd = getsd(ctx, sb,s);
		if (sd < 0) {
			closesocket(s);
			return -1;
		}
	}

	sb->ftable[sd-1] = SF_BLOCKING;
	if (faketype == SOCK_DGRAM || protocol != IPPROTO_TCP)
		sb->ftable[sd-1] |= SF_DGRAM;

	ioctlsocket(s,FIONBIO,&nonblocking);
	BSDTRACE((_T(" -> Socket=%d %x\n"),sd,s));

	if (type == SOCK_RAW) {
		if (protocol==IPPROTO_UDP) {
			sb->ftable[sd-1] |= SF_RAW_UDP;
		} else if (protocol==IPPROTO_ICMP) {
			struct sockaddr_in sin = { 0 };

			sin.sin_family = AF_INET;
			sin.sin_addr.s_addr = INADDR_ANY;
			if (bind(s,(struct sockaddr *)&sin,sizeof(sin)))
				write_log (_T("IPPROTO_ICMP socket bind() failed: %d\n"), WSAGetLastError ());
		} else if (protocol==IPPROTO_RAW) {
			sb->ftable[sd-1] |= SF_RAW_RAW;
		}
	}
	callfdcallback (ctx, sb, sd - 1, FDCB_ALLOC);
	return sd-1;
}

int host_socket_address(TrapContext *ctx, SB, SOCKET_TYPE s,
	bsdsock_address *value, bsdsock_address_operation operation)
{
	struct sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_port = htons(value->port);
	address.sin_addr.s_addr = htonl(value->address);
	int length = sizeof(address);
	int result;
	if (operation == BSDADDR_BIND)
		result = ::bind(s, (struct sockaddr*)&address, length);
	else if (operation == BSDADDR_LOCAL)
		result = getsockname(s, (struct sockaddr*)&address, &length);
	else
		result = getpeername(s, (struct sockaddr*)&address, &length);
	if (result < 0) {
		SETERRNO;
		return -1;
	}
	value->family = 2;
	value->port = ntohs(address.sin_port);
	value->address = ntohl(address.sin_addr.s_addr);
	return 0;
}

uae_u32 host_listen(TrapContext *ctx, SB, uae_u32 sd, uae_u32 backlog)
{
	SOCKET s;
	uae_u32 success = -1;

	sd++;
	BSDTRACE((_T("listen(%d,%d) -> "), sd, backlog));
	s = getsock(ctx, sb, sd);

	if (s != INVALID_SOCKET) {
		if ((success = listen(s,backlog)) != 0) {
			SETERRNO;
			BSDTRACE((_T("failed (%d)\n"),sb->sb_errno));
		} else
			BSDTRACE((_T("OK\n")));
	} else {
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
	}
	return success;
}

static uae_s64 socket_timeout(SOCKET s, bool reading)
{
	DWORD milliseconds = 0;
	int length = sizeof(milliseconds);
	getsockopt(s, SOL_SOCKET, reading ? SO_RCVTIMEO : SO_SNDTIMEO,
		(char*)&milliseconds, &length);
	return milliseconds ? (uae_s64)milliseconds * 1000 : -1;
}

void host_accept(TrapContext *ctx, SB, uae_u32 sd, uae_u32 name, uae_u32 namelen)
{
	sb->resultval = -1;
	SOCKET s = getsock(ctx, sb, sd + 1);
	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
		return;
	}
	uae_u32 capacity = 0;
	if (name) {
		if (!namelen || !trap_valid_address(ctx, namelen, 4)) {
			bsdsocklib_seterrno(ctx, sb, 14);
			return;
		}
		capacity = trap_get_long(ctx, namelen);
		if ((uae_s32)capacity < 0 || !trap_valid_address(ctx, name, capacity < 16 ? capacity : 16)) {
			bsdsocklib_seterrno(ctx, sb, 14);
			return;
		}
	}
	bsdsock_deadline deadline(socket_timeout(s, true));
	sockaddr_in address = {};
	int length = sizeof(address);
	SOCKET accepted;
	for (;;) {
		accepted = accept(s, (sockaddr*)&address, &length);
		if (accepted != INVALID_SOCKET)
			break;
		SETERRNO;
		if (sb->sb_errno != 35 || !(sb->ftable[sd] & SF_BLOCKING) ||
			!bsdsock_wait_io(ctx, sb, s, BSDPOLL_READ, deadline))
			return;
	}
	WSAAsyncSelect(accepted, hWndSelector ? hAmigaSockWnd : bsd->hSockWnd, 0, 0);
	unsigned long nonblocking = 1;
	ioctlsocket(accepted, FIONBIO, &nonblocking);
	int descriptor = getsd(ctx, sb, accepted);
	if (descriptor < 0) {
		closesocket(accepted);
		return;
	}
	sb->ftable[descriptor - 1] = sb->ftable[sd] & ~(REP_ALL | SET_ALL | SF_BLOCKINGINPROGRESS);
	callfdcallback(ctx, sb, descriptor - 1, FDCB_ALLOC);
	if (name) {
		bsdsock_address value = { ntohl(address.sin_addr.s_addr), ntohs(address.sin_port), 2 };
		bsdsock_write_address(ctx, sb, name, capacity, &value);
		trap_put_long(ctx, namelen, 16);
	}
	sb->resultval = descriptor - 1;
}

typedef enum
{
	connect_req,
	recvfrom_req,
	sendto_req,
#if 0
	abort_req,
#endif
	last_req
} threadsock_e;

struct threadsock_packet
{
	threadsock_e packet_type;
	union
	{
		struct sendto_params
		{
			uae_char *buf;
			uae_char *realpt;
			uae_u32 sd;
			uae_u32 len;
			uae_u32 flags;
			uae_u32 to;
			uae_u32 tolen;
		} sendto_s;
		struct recvfrom_params
		{
			uae_char *realpt;
			uae_u32 addr;
			uae_u32 len;
			uae_u32 flags;
			struct sockaddr *rp_addr;
			int *hlen;
		} recvfrom_s;
		struct connect_params
		{
			uae_char *buf;
			uae_u32 namelen;
		} connect_s;
		struct abort_params
		{
			SOCKET *newsock;
		} abort_s;
	} params;
	SOCKET s;
	SB;
	int wscnt;
} sockreq;

// sockreg.sb may be gone if thread dies at right time.. fixme.. */

static BOOL HandleStuff(void)
{
	BOOL quit = FALSE;
	SB = NULL;
	BOOL handled = TRUE;
	TrapContext *ctx = NULL;

	if (bsd->hSockReq) {
		// 100ms sleepiness might need some tuning...
		//if(WaitForSingleObject( hSockReq, 100 ) == WAIT_OBJECT_0 )
		{
			BSDTRACE((_T("sockreq start %d:%d\n"), sockreq.packet_type,sockreq.wscnt));
			switch(sockreq.packet_type)
			{
			case connect_req:
				sockreq.sb->resultval = connect(sockreq.s,(struct sockaddr *)(sockreq.params.connect_s.buf),sockreq.params.connect_s.namelen);
				break;
			case sendto_req:
				if(sockreq.params.sendto_s.to) {
					sockreq.sb->resultval = sendto(sockreq.s,sockreq.params.sendto_s.realpt,sockreq.params.sendto_s.len,sockreq.params.sendto_s.flags,(struct sockaddr *)(sockreq.params.sendto_s.buf),sockreq.params.sendto_s.tolen);
				} else {
					sockreq.sb->resultval = send(sockreq.s,sockreq.params.sendto_s.realpt,sockreq.params.sendto_s.len,sockreq.params.sendto_s.flags);
				}
				break;
			case recvfrom_req:
				if(sockreq.params.recvfrom_s.addr) {
					sockreq.sb->resultval = recvfrom(sockreq.s, sockreq.params.recvfrom_s.realpt, sockreq.params.recvfrom_s.len,
						sockreq.params.recvfrom_s.flags, sockreq.params.recvfrom_s.rp_addr,
						sockreq.params.recvfrom_s.hlen);

				} else {
					sockreq.sb->resultval = recv(sockreq.s, sockreq.params.recvfrom_s.realpt, sockreq.params.recvfrom_s.len,
						sockreq.params.recvfrom_s.flags);
				}
				//  WinSock UDP WSAEMSGSIZE workaround
				if (sockreq.sb->resultval == -1 && WSAGetLastError() == WSAEMSGSIZE) {
					int v = 0, len = sizeof(v);
					if (!getsockopt(sockreq.s, SOL_SOCKET, SO_TYPE, (char*)&v, &len)) {
						if (v == SOCK_DGRAM) {
							sockreq.sb->resultval = sockreq.params.recvfrom_s.len;
						}
					}
					if (sockreq.sb->resultval == -1) {
						WSASetLastError(WSAEMSGSIZE);
					}
				}
				break;

			case last_req:
			default:
				write_log (_T("BSDSOCK: Invalid sock-thread request!\n"));
				handled = FALSE;
				break;
			}
			if(handled) {
				if(sockreq.sb->resultval == SOCKET_ERROR) {
					sb = sockreq.sb;
					SETERRNO;
				}
			}
			BSDTRACE((_T("sockreq end %d,%d,%d:%d\n"), sockreq.packet_type,sockreq.sb->resultval,sockreq.sb->sb_errno,sockreq.wscnt));
			SetEvent(bsd->hSockReqHandled);
		}
	} else {
		quit = TRUE;
	}
	return quit;
}

static LRESULT CALLBACK SocketWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	if(message >= 0xB000 && message < 0xB000 + MAXPENDINGASYNC * 2) {
		BSDTRACE((_T("sockmsg(0x%x[%d], 0x%x, 0x%x)\n"), message, (message - 0xb000) / 2, wParam, lParam));
		sockmsg(message, wParam, lParam);
		return 0;
	}
	return DefWindowProc(hwnd, message, wParam, lParam);
}

static unsigned int sock_thread2(void *blah)
{
	unsigned int result = 0;
	HANDLE WaitHandle;
	MSG msg;

	if(bsd->hSockWnd) {
		// Make sure we're outrunning the wolves
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

		while(bsd->hSockThread && bsd->hSockWnd) {
			DWORD wait;
			WaitHandle = bsd->hSockReq;
			wait = MsgWaitForMultipleObjects (1, &WaitHandle, FALSE, INFINITE, QS_POSTMESSAGE);
			if (wait == WAIT_ABANDONED_0)
				break;
			if (wait == WAIT_OBJECT_0) {
				if (!bsd->hSockThread || !bsd->hSockWnd)
					break;
				if (HandleStuff()) // See if its time to quit...
					break;
			} else if (wait == WAIT_OBJECT_0 + 1) {
				if (!bsd->hSockThread || !bsd->hSockWnd)
					break;
				while(PeekMessage(&msg, NULL, WM_USER, 0xB000 + MAXPENDINGASYNC * 2, PM_REMOVE)) {
					TranslateMessage(&msg);
					DispatchMessage(&msg);
				}
			}
		}
	}
	write_log (_T("BSDSOCK: We have exited our sock_thread()\n"));
	THREADEND(result);
	return result;
}

static unsigned int __stdcall sock_thread(void *p)
{
	__try {
		return sock_thread2 (p);
	} __except(WIN32_ExceptionFilter (GetExceptionInformation (), GetExceptionCode ())) {
	}
	return 0;
}

void host_connect(TrapContext *ctx, SB, uae_u32 sd, uae_u32 name, uae_u32 namelen)
{
	sb->resultval = -1;
	SOCKET s = getsock(ctx, sb, sd + 1);
	bsdsock_address value;
	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
		return;
	}
	if (!bsdsock_read_address(ctx, sb, name, namelen, &value)) {
		return;
	}
	sockaddr_in address = {};
	address.sin_family = value.family == 0 ? AF_UNSPEC : AF_INET;
	address.sin_port = htons(value.port);
	address.sin_addr.s_addr = htonl(value.address);
	bsdsock_deadline deadline(socket_timeout(s, false));
	forget_windows_socket_error(s);
	sb->resultval = connect(s, (sockaddr*)&address, sizeof(address));
	if (sb->resultval == 0)
		return;
	SETERRNO;
	if (sb->sb_errno != 35)
		return;
	if (!(sb->ftable[sd] & SF_BLOCKING)) {
		bsdsocklib_seterrno(ctx, sb, 36); /* EINPROGRESS */
		return;
	}
	if (!bsdsock_wait_io(ctx, sb, s, BSDPOLL_WRITE, deadline))
		return;
	int error = bsdsock_get_socket_error(s);
	bsdsocklib_seterrno(ctx, sb, error);
	sb->resultval = error ? -1 : 0;
}


#if 0
struct ip {
	u_char	ip_v:4;			/*  0 version */
	u_char	ip_hl:4;		/*  0 header length */
	u_char	ip_tos;			/*  1 type of service */
	short	ip_len;			/*  2 total length */
	u_short	ip_id;			/*  4 identification */
	short	ip_off;			/*  6 fragment offset field */
	u_char	ip_ttl;			/*  8 time to live */
	u_char	ip_p;			/*  9 protocol */
	u_short	ip_sum;			/* 10 checksum */
	struct	in_addr ip_src,ip_dst;	/* 12 source and dest address */
};  /* 20 */
struct udphdr {
	u_short	uh_sport;		/* 20 source port */
	u_short	uh_dport;		/* 22 destination port */
	short	uh_ulen;		/* 24 udp length */
	u_short	uh_sum;			/* 26 udp checksum */
}; /* 28 */

#endif

void host_sendto (TrapContext *ctx, SB, uae_u32 sd, uae_u32 msg, uae_u8 *hmsg, uae_u32 len, uae_u32 flags, uae_u32 to, uae_u32 tolen)
{
	SOCKET s;
	char *realpt;
	uae_char buf[MAXADDRLEN];
	SOCKADDR_IN *sa = NULL;
	int iCut = 0;
	static int wscounter;
	int wscnt;

	wscnt = ++wscounter;


	if (to)
		BSDTRACE((_T("sendto(%d,0x%x,%p,%d,0x%x,0x%x,%d):%d-> "),sd,msg,hmsg,len,flags,to,tolen,wscnt));
	else
		BSDTRACE((_T("send(%d,0x%x,%p,%d,%d):%d -> "),sd,msg,hmsg,len,flags,wscnt));

	sd++;
	s = getsock(ctx, sb, sd);

	if (s != INVALID_SOCKET) {
		if (hmsg == NULL) {
			if (!addr_valid (_T("host_sendto1"), msg, 4))
				return;
			realpt = (char*)get_real_address (msg);
		} else {
			realpt = (char*)hmsg;
		}

		if (ISBSDTRACE) {
			write_log(_T("FT %08x "), sb->ftable[sd - 1]);
			for (int i = 0; i < 28; i++) {
				if (i > 0)
					write_log(_T("."));
				write_log(_T("%02X"), (uae_u8)realpt[i]);
			}
			write_log(_T(" -> "));
		}

		if (to) {
			if (tolen > sizeof buf) {
				write_log (_T("BSDSOCK: WARNING - Target address in sendto() too large (%d):%d!\n"), tolen,wscnt);
				sb->resultval = -1;
				bsdsocklib_seterrno(ctx, sb, 22); // EINVAL
				goto error;
			} else {
				if (!addr_valid (_T("host_sendto2"), to, tolen))
					return;
				memcpy(buf, get_real_address (to), tolen);
				// some Amiga software sets this field to bogus values
				sa = (SOCKADDR_IN*)buf;
				prephostaddr(sa);
			}
		}
		if (sb->ftable[sd-1] & SF_RAW_RAW) {
			if (realpt[9] == IPPROTO_ICMP) {
				struct sockaddr_in sin;

				shutdown(s,1);
				closesocket(s);
				s = socket(AF_INET,SOCK_RAW,IPPROTO_ICMP);

				sin.sin_family = AF_INET;
				sin.sin_addr.s_addr = INADDR_ANY;
				sin.sin_port = htons(realpt[20] * 256 + realpt[21]);
				bind(s,(struct sockaddr *)&sin,sizeof(sin));

				sb->dtable[sd-1] = s;
				sb->ftable[sd-1]&= ~SF_RAW_RAW;
				sb->ftable[sd-1]|= SF_RAW_RICMP;
			} else if (realpt[9] == IPPROTO_UDP) {
				struct sockaddr_in sin;

				shutdown(s,1);
				closesocket(s);
				s = socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);

				sin.sin_family = AF_INET;
				sin.sin_addr.s_addr = INADDR_ANY;
				sin.sin_port = htons(realpt[20] * 256 + realpt[21]);
				bind(s,(struct sockaddr *)&sin,sizeof(sin));

				sb->dtable[sd-1] = s;
				sb->ftable[sd-1]&= ~SF_RAW_RAW;
				sb->ftable[sd-1]|= SF_RAW_RUDP;
			} else {
				write_log(_T("Unknown RAW protocol %d\n"), realpt[9]);
				sb->resultval = -1;
				bsdsocklib_seterrno(ctx, sb, 22); // EINVAL
				goto error;
			}
		}

		bsdsock_deadline deadline(socket_timeout(s, false));
		BEGINBLOCKING;

		for (;;) {

			PREPARE_THREAD;

			if (sb->ftable[sd - 1] & SF_RAW_UDP) {
				// Copy DST-Port
				sa->sin_port = htons(realpt[2] * 256 + realpt[3]);
				iCut = 8;
			} else if (sb->ftable[sd - 1] & SF_RAW_RUDP) {
				int iTTL = realpt[8];
				setsockopt(s,IPPROTO_IP,IP_TTL,(char*) &iTTL,sizeof(iTTL));
				// Copy DST-Port
				sa->sin_port = htons(realpt[22] * 256 + realpt[23]);
				iCut = 28;
			} else if (sb->ftable[sd - 1] & SF_RAW_RICMP) {
				int iTTL = realpt[8];
				setsockopt(s,IPPROTO_IP,IP_TTL,(char*) &iTTL,sizeof(iTTL));
				iCut = 20;
			}

			sockreq.params.sendto_s.realpt = realpt + iCut;
			sockreq.params.sendto_s.len = len - iCut;
			sockreq.packet_type = sendto_req;
			sockreq.s = s;
			sockreq.sb = sb;
			sockreq.params.sendto_s.buf = buf;
			sockreq.params.sendto_s.sd = sd;
			sockreq.params.sendto_s.flags = flags;
			sockreq.params.sendto_s.to = to;
			sockreq.params.sendto_s.tolen = tolen;
			sockreq.wscnt = wscnt;

			TRIGGER_THREAD;

			if (sb->resultval >= 0)
				sb->resultval += iCut;

			if (sb->resultval == -1) {
				if (sb->sb_errno != WSAEWOULDBLOCK - WSABASEERR || !(sb->ftable[sd - 1] & SF_BLOCKING))
					break;
			} else {
				sb->bytestransmitted += sb->resultval;
				break;
			}

			if (!bsdsock_wait_io(ctx, sb, s, BSDPOLL_WRITE, deadline))
				break;
		}

		ENDBLOCKING;

	} else {
		sb->resultval = -1;
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
	}

error:
	if (sb->resultval == -1)
		BSDTRACE((_T("sendto failed (%d):%d\n"),sb->sb_errno,wscnt));
	else
		BSDTRACE((_T("sendto %d:%d\n"),sb->resultval,wscnt));
}

void host_recvfrom(TrapContext *ctx, SB, uae_u32 sd, uae_u32 msg, uae_u8 *hmsg, uae_u32 len, uae_u32 flags, uae_u32 addr, uae_u32 addrlen)
{
	SOCKET s;
	uae_char *realpt;
	struct sockaddr *rp_addr = NULL;
	int hlen = sizeof(sockaddr_in);
	uae_u32 capacity = 0;
	sockaddr_in native_address = {};
	int waitall, waitallgot;
	static int wscounter;
	int wscnt;

	wscnt = ++wscounter;

	if (addr)
		BSDTRACE((_T("recvfrom(%d,0x%x,%p,%d,0x%x,0x%x,%d):%d -> "),sd,msg,hmsg,len,flags,addr,get_long (addrlen),wscnt));
	else
		BSDTRACE((_T("recv(%d,0x%x,%p,%d,0x%x):%d -> "),sd,msg,hmsg,len,flags,wscnt));

	sd++;
	s = getsock(ctx, sb,sd);

	if (s != INVALID_SOCKET) {
		if (hmsg == NULL) {
			if (!addr_valid (_T("host_recvfrom1"), msg, 4))
				return;
			realpt = (char*)get_real_address (msg);
		} else {
			realpt = (char*)hmsg;
		}

		if (addr) {
			if (!addr_valid (_T("host_recvfrom1"), addrlen, 4))
				return;
			capacity = trap_get_long(ctx, addrlen);
			if (!addr_valid (_T("host_recvfrom2"), addr, capacity < 16 ? capacity : 16))
				return;
			rp_addr = (struct sockaddr *)&native_address;
		}

		bsdsock_deadline deadline(socket_timeout(s, true));
		BEGINBLOCKING;

		waitall = (flags & 0x40) && !(sb->ftable[sd - 1] & SF_DGRAM);
		flags &= ~0x40;
		waitallgot = 0;

		for (;;) {

			PREPARE_THREAD;

			sockreq.packet_type = recvfrom_req;
			sockreq.s = s;
			sockreq.sb = sb;
			sockreq.params.recvfrom_s.addr = addr;
			sockreq.params.recvfrom_s.flags = flags;
			sockreq.params.recvfrom_s.hlen = &hlen;
			sockreq.params.recvfrom_s.len = len;
			sockreq.params.recvfrom_s.realpt = realpt;
			sockreq.params.recvfrom_s.rp_addr = rp_addr;
			sockreq.wscnt = wscnt;

			TRIGGER_THREAD;

			if (waitall) {
				if (sb->resultval > 0) {
					int l = sb->resultval;
					realpt += l;
					len -= l;
					sb->bytesreceived += l;
					waitallgot += l;
					if (len <= 0) {
						sb->resultval = waitallgot;
						break;
					} else {
						sb->sb_errno = WSAEWOULDBLOCK - WSABASEERR;
						sb->resultval = -1;
					}
				} else if (sb->resultval == 0) {
					sb->resultval = waitallgot;
				}
			}


			if (sb->resultval == -1) {
				if (sb->sb_errno == WSAEWOULDBLOCK - WSABASEERR && (sb->ftable[sd-1] & SF_BLOCKING)) {
					if (!bsdsock_wait_io(ctx, sb, s, BSDPOLL_READ, deadline)) {
						if (waitallgot)
							sb->resultval = waitallgot;
						break;
					}
				} else
					break;
			} else
				break;
		}

		ENDBLOCKING;

		if (addr && sb->resultval >= 0) {
			bsdsock_address value = { ntohl(native_address.sin_addr.s_addr),
				ntohs(native_address.sin_port), 2 };
			bsdsock_write_address(ctx, sb, addr, capacity, &value);
			trap_put_long(ctx, addrlen, 16);
		}
	} else {
		sb->resultval = -1;
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
	}

	if (sb->resultval == -1)
		BSDTRACE((_T("recv failed (%d):%d\n"),sb->sb_errno,wscnt));
	else
		BSDTRACE((_T("recv %d:%d\n"),sb->resultval,wscnt));
}

uae_u32 host_shutdown(TrapContext *ctx, SB, uae_u32 sd, uae_u32 how)
{
	SOCKET s;

	BSDTRACE((_T("shutdown(%d,%d) -> "),sd,how));
	sd++;
	s = getsock(ctx, sb,sd);

	if (s != INVALID_SOCKET) {
		if (shutdown(s,how)) {
			SETERRNO;
			BSDTRACE((_T("failed (%d)\n"),sb->sb_errno));
		} else {
			BSDTRACE((_T("OK\n")));
			return 0;
		}
	} else {
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
	}

	return -1;
}

int host_socket_events(TrapContext *ctx, SB, int sd, SOCKET_TYPE s, int events)
{
	bsdsock_guard guard;
	long nativeevents = 0;
	if (events & REP_ACCEPT) nativeevents |= FD_ACCEPT;
	if (events & REP_CONNECT) nativeevents |= FD_CONNECT;
	if (events & REP_OOB) nativeevents |= FD_OOB;
	if (events & REP_READ) nativeevents |= FD_READ;
	if (events & REP_WRITE) nativeevents |= FD_WRITE;
	if (events & REP_CLOSE) nativeevents |= FD_CLOSE;
	if (!sb->host->messages[sd] && !events)
		return 0;
	if (!sb->host->messages[sd])
		sb->host->messages[sd] = allocasyncmsg(ctx, sb, sd + 1, s);
	if (!sb->host->messages[sd])
		return -1;
	if (WSAAsyncSelect(s, hWndSelector ? hAmigaSockWnd : bsd->hSockWnd,
		sb->host->messages[sd], nativeevents) == SOCKET_ERROR) {
		SETERRNO;
		return -1;
	}
	return 0;
}

int host_socket_error(SOCKET_TYPE s)
{
	bsdsock_guard guard;
	int error = 0;
	int length = sizeof(error);
	if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&error, &length) < 0)
		return WSAGetLastError() - WSABASEERR;
	int type = 0;
	length = sizeof(type);
	if (!getsockopt(s, SOL_SOCKET, SO_TYPE, (char*)&type, &length) && type == SOCK_STREAM) {
		if (!error) {
			reported_stream_errors.erase(s);
		} else {
			auto reported = reported_stream_errors.find(s);
			if (reported != reported_stream_errors.end() && reported->second == error)
				return 0;
			reported_stream_errors[s] = error;
		}
	}
	return error ? error - WSABASEERR : 0;
}

int host_socket_option(TrapContext *ctx, SB, SOCKET_TYPE s,
	uae_u32 level, uae_u32 name, bsdsock_option *option, bool get)
{
	if (get && level == 0xffff && name == 0x1007) {
		option->value[0] = bsdsock_get_socket_error(s);
		return 0;
	}
	/* Raw ICMP headers are supplied by the existing Windows raw adapter. */
	if (!get && level == IPPROTO_IP && name == IP_HDRINCL)
		return 0;
	uae_u32 value = option->value[0];
	struct linger linger = { (u_short)option->value[0], (u_short)option->value[1] };
	void *data = &value;
	int length = sizeof(value);
	if (option->kind == BSDOPT_BYTES) {
		data = option->bytes;
		length = option->length;
	} else if (option->kind == BSDOPT_LINGER) {
		if (!get && (option->value[0] > 65535 || option->value[1] > 65535)) {
			bsdsocklib_seterrno(ctx, sb, 22);
			return -1;
		}
		data = &linger;
		length = sizeof(linger);
	} else if (option->kind == BSDOPT_TIMEVAL) {
		uae_u64 milliseconds = (uae_u64)option->value[0] * 1000 +
			(option->value[1] + 999) / 1000;
		if (!get && milliseconds > 0xffffffffU) {
			bsdsocklib_seterrno(ctx, sb, 22);
			return -1;
		}
		value = (uae_u32)milliseconds;
	}
	int result = get ? getsockopt(s, level, name, (char*)data, &length) :
		setsockopt(s, level, name, (const char*)data, length);
	if (result == SOCKET_ERROR) {
		SETERRNO;
		return -1;
	}
	if (get) {
		switch (option->kind) {
		case BSDOPT_BYTES: option->length = length; break;
		case BSDOPT_LINGER:
			option->value[0] = linger.l_onoff;
			option->value[1] = linger.l_linger;
			break;
		case BSDOPT_TIMEVAL:
			option->value[0] = value / 1000;
			option->value[1] = (value % 1000) * 1000;
			break;
		default:
			option->value[0] = level == SOL_SOCKET && name == SO_ERROR && value ?
				value - WSABASEERR : value;
			break;
		}
	}
	return 0;
}

#define MAX_NET_INTERFACES 30
struct bsdsock_interface_info {
	bool inuse;
	int mtu;
	int metric;
	uae_u8 mac[6];
	bool hasmac;
};
static INTERFACE_INFO *net_interfaces;
static bsdsock_interface_info *net_interfaces2;
static int net_interfaces_num;

static void get_net_if_extra(void)
{
	xfree(net_interfaces2);
	net_interfaces2 = NULL;
	DWORD ret = 16 * 1024;
	DWORD gaaFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
	IP_ADAPTER_ADDRESSES *ipaa = (IP_ADAPTER_ADDRESSES*)malloc(ret);
	if (GetAdaptersAddresses(AF_INET, gaaFlags, NULL, ipaa, &ret) == ERROR_BUFFER_OVERFLOW) {
		xfree(ipaa);
		ipaa = (IP_ADAPTER_ADDRESSES*)malloc(ret);
		if (GetAdaptersAddresses(AF_INET, gaaFlags, NULL, ipaa, &ret) != ERROR_SUCCESS) {
			xfree(ipaa);
			ipaa = NULL;
		}
	}
	if (ipaa) {
		net_interfaces2 = xcalloc(struct bsdsock_interface_info, MAX_NET_INTERFACES);
		if (net_interfaces2) {
			for (int i = 0; i < net_interfaces_num; i++) {
				INTERFACE_INFO* ii = &net_interfaces[i];
				struct bsdsock_interface_info *ii2 = &net_interfaces2[i];
				IP_ADAPTER_ADDRESSES *ipa = ipaa;
				while (ipa && ii2->inuse == false) {
					if (ipa->Ipv4Enabled && (ipa->IfType == IF_TYPE_ETHERNET_CSMACD || ipa->IfType == IF_TYPE_IEEE80211)) {
						PIP_ADAPTER_UNICAST_ADDRESS pua = ipa->FirstUnicastAddress;
						while (pua) {
							if (pua->Address.iSockaddrLength == 16 && !memcmp(pua->Address.lpSockaddr, &ii->iiAddress.Address, 16)) {
								ii2->mtu = ipa->Mtu;
								if (ipa->PhysicalAddressLength == 6) {
									memcpy(ii2->mac, ipa->PhysicalAddress, 6);
									ii2->hasmac = true;
								}
								ii2->metric = ipa->Ipv4Metric;
								ii2->inuse = true;
							}
							pua = pua->Next;
						}
					}
					ipa = ipa->Next;
				}
			}
		}
		xfree(ipaa);
	}
}

static int get_net_if(TrapContext *ctx, uaecptr addr, bool extra)
{
	char name[17];
	trap_get_bytes(ctx, name, addr, 16);
	name[16] = 0;
	if (name[0] == 'l' && name[1] == 'o' && name[2] == 0) {
		for (int i = 0; i < net_interfaces_num; i++) {
			if (net_interfaces[i].iiFlags & IFF_LOOPBACK) {
				return i;
			}
		}
	}
	if (name[0] == 'e' && name[1] == 't' && name[2] == 'h') {
		int num = atoi(name + 3);
		if (num == 0 && name[3] != '0') {
			return -1;
		}
		if (num >= net_interfaces_num) {
			return -1;
		}
		// query extra information only if needed (MTU, Metric, MAC)
		if (extra && !net_interfaces2) {
			get_net_if_extra();
		}
		return num;
	}
	return -1;
}

int host_socket_blocking(TrapContext *ctx, SB, SOCKET_TYPE s, bool blocking)
{
	/* Native sockets stay nonblocking; the common wait implements blocking. */
	return 0;
}

uae_u32 host_socket_ioctl(TrapContext *ctx, SB, uae_u32 sd, uae_u32 request, uae_u32 arg)
{
	SOCKET s;
	uae_u32 data;
	int success = SOCKET_ERROR;

	BSDTRACE((_T("IoctlSocket(%d,0x%x,0x%x) "),sd,request,arg));
	sd++;
	s = getsock(ctx, sb,sd);

	if (s != INVALID_SOCKET) {
		switch (request)
		{
		case FIONREAD:
			ioctlsocket(s,request,(u_long *)&data);
			BSDTRACE((_T("[FIONREAD] -> %d\n"),data));
			trap_put_long(ctx, arg, data);
			success = 0;
			break;
		case SIOCGIFFLAGS:
			{
				int idx = get_net_if(ctx, arg, false);
				if (idx >= 0) {
					INTERFACE_INFO *ii = &net_interfaces[idx];
					if (ii) {
						uae_u16 flags = 0;
						if (ii->iiFlags & IFF_UP) {
							flags |= 1;
							flags |= 0x40; // IFF_RUNNING
						}
						if (ii->iiFlags & IFF_BROADCAST) {
							flags |= 2;
						}
						if (ii->iiFlags & IFF_LOOPBACK) {
							flags |= 8;
						}
						if (ii->iiFlags & IFF_POINTTOPOINT) {
							flags |= 0x10;
						}
						if (ii->iiFlags & IFF_MULTICAST) {
							flags |= 0x8000;
						}
						trap_put_word(ctx, arg + 16, flags);
						success = 0;
					}
				}
			}
		break;
		case SIOCGIFMTU:
		case SIOCGIFMETRIC:
		case SIOCGIFPHYS:
			{
				int idx = get_net_if(ctx, arg, true);
				if (idx >= 0 && net_interfaces2) {
					struct bsdsock_interface_info *ii2 = &net_interfaces2[idx];
					if (ii2 && ii2->inuse) {
						if (request == SIOCGIFMETRIC) {
							trap_put_long(ctx, arg + 16, ii2->metric);
							success = 0;
						} else if (request == SIOCGIFMTU) {
							trap_put_long(ctx, arg + 16, ii2->mtu);
							success = 0;
						} else if (request == SIOCGIFPHYS) {
							if (ii2->hasmac) {
								trap_put_bytes(ctx, ii2->mac, arg + 16, 6);
								success = 0;
							}
						}
					}
				}
			}
		break;
		case SIOCGIFADDR:
		case SIOCGIFNETMASK:
		case SIOCGIFBRDADDR:
			{
				int idx = get_net_if(ctx, arg, false);
				if (idx >= 0) {
					INTERFACE_INFO *ii = &net_interfaces[idx];
					if (ii) {
						sockaddr_gen *sa = &ii->iiAddress;
						if (request == SIOCGIFNETMASK) {
							sa = &ii->iiNetmask;
						} else if (request == SIOCGIFBRDADDR) {
							sa = &ii->iiBroadcastAddress;
						}
						trap_put_byte(ctx, arg + 16, 16);
						trap_put_byte(ctx, arg + 17, (uae_u8)sa->Address.sa_family);
						trap_put_bytes(ctx, sa->Address.sa_data, arg + 16 + 2, 14);
						success = 0;
					}
				}
			}
		break;
		case SIOCGIFCONF:
			{
				xfree(net_interfaces);
				xfree(net_interfaces2);
				net_interfaces2 = NULL;
				net_interfaces_num = 0;
				net_interfaces = xcalloc(INTERFACE_INFO, MAX_NET_INTERFACES);
				if (net_interfaces) {
					DWORD ret;
					if (WSAIoctl(s, SIO_GET_INTERFACE_LIST, NULL, 0, (LPVOID*)net_interfaces, MAX_NET_INTERFACES * sizeof(INTERFACE_INFO), &ret, NULL, NULL) != SOCKET_ERROR) {
						net_interfaces_num = ret / sizeof(INTERFACE_INFO);
						int cnt = 0;
						int bytes = trap_get_long(ctx, arg);
						uaecptr ptr = trap_get_long(ctx, arg + 4);
						int ethcnt = 0;
						int bytecnt = 0;
						for (int i = 0; i < net_interfaces_num; i++) {
							INTERFACE_INFO *ii = &net_interfaces[i];
							if (bytes < 32) {
								break;
							}
							// fake names
							if (ii->iiFlags & IFF_LOOPBACK) {
								trap_put_string(ctx, "lo", ptr, 16);
							} else {
								char tmp[10];
								sprintf(tmp, "eth%d", ethcnt++);
								trap_put_string(ctx, tmp, ptr, 16);
							}
							trap_put_byte(ctx, ptr + 16, 16);
							trap_put_byte(ctx, ptr + 17, (uae_u8)ii->iiAddress.Address.sa_family);
							trap_put_bytes(ctx, ii->iiAddress.Address.sa_data, ptr + 16 + 2, 14);
							ptr += 32;
							bytes -= 32;
							bytecnt += 32;
						}
						trap_put_long(ctx, arg, bytecnt);
						success = 0;
					}
				}
			}
			break;

		default:
			write_log (_T("BSDSOCK: WARNING - Unknown IoctlSocket request: 0x%08lx\n"), request);
			bsdsocklib_seterrno(ctx, sb, 22); // EINVAL
			break;
		}
	}

	return success;
}

int host_CloseSocket(TrapContext *ctx, SB, int sd)
{
	unsigned int wMsg;
	SOCKET s;

	BSDTRACE((_T("CloseSocket(%d) -> "),sd));
	sd++;

	s = getsock(ctx, sb,sd);
	if (s != INVALID_SOCKET) {

		if (sb->host->messages[sd-1]) {
			bsd->asyncsb[(sb->host->messages[sd-1]-0xb000)/2] = NULL;
			sb->host->messages[sd-1] = 0;
		}

		if (checksd(ctx, sb ,sd) == true)
			return 0;

		BEGINBLOCKING;

		for (;;) {

			shutdown(s,1);
			if (!closesocket(s)) {
				forget_windows_socket_error(s);
				releasesock(ctx, sb, sd);
				BSDTRACE((_T("OK\n")));
				return 0;
			}

			SETERRNO;

			if (sb->sb_errno != WSAEWOULDBLOCK-WSABASEERR || !(sb->ftable[sd-1] & SF_BLOCKING))
				break;

			if ((wMsg = allocasyncmsg(ctx, sb, sd, s)) != 0) {
				WSAAsyncSelect(s,hWndSelector ? hAmigaSockWnd : bsd->hSockWnd,wMsg,FD_CLOSE);

				WAITSIGNAL;

				cancelasyncmsg(ctx, wMsg);

				if (sb->eintr) {
					BSDTRACE((_T("[interrupted]\n")));
					break;
				}
			} else
				break;
		}

		ENDBLOCKING;
	} else {
		bsdsocklib_seterrno(ctx, sb, 9); /* EBADF */
	}

	BSDTRACE((_T("failed (%d)\n"),sb->sb_errno));

	return -1;
}

struct bsdsock_wait {
	SOCKET reader, writer;
};

bsdsock_wait *host_wait_create()
{
	SOCKET reader = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	SOCKET writer = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int length = sizeof(address);
	unsigned long nonblocking = 1;
	if (reader == INVALID_SOCKET || writer == INVALID_SOCKET ||
		bind(reader, (sockaddr*)&address, length) == SOCKET_ERROR ||
		getsockname(reader, (sockaddr*)&address, &length) == SOCKET_ERROR ||
		connect(writer, (sockaddr*)&address, length) == SOCKET_ERROR ||
		ioctlsocket(reader, FIONBIO, &nonblocking) == SOCKET_ERROR ||
		ioctlsocket(writer, FIONBIO, &nonblocking) == SOCKET_ERROR) {
		if (reader != INVALID_SOCKET) closesocket(reader);
		if (writer != INVALID_SOCKET) closesocket(writer);
		return NULL;
	}
	bsdsock_wait *wait = new bsdsock_wait;
	wait->reader = reader;
	wait->writer = writer;
	return wait;
}

void host_wait_destroy(bsdsock_wait *wait)
{
	closesocket(wait->reader);
	closesocket(wait->writer);
	delete wait;
}

void host_wait_cancel(bsdsock_wait *wait)
{
	char byte = 1;
	send(wait->writer, &byte, 1, 0);
}

/* Winsock permits caller-sized fd_set arrays. Keep the count and handles
 * in aligned storage so the Windows header's default limit is irrelevant. */
class native_socket_set {
	std::vector<SOCKET> storage;
public:
	explicit native_socket_set(unsigned int capacity)
		: storage((sizeof(fd_set) + sizeof(SOCKET) - 1) / sizeof(SOCKET) + capacity) {}
	fd_set *get() { return reinterpret_cast<fd_set*>(storage.data()); }
	fd_set *optional() { return get()->fd_count ? get() : NULL; }
	SOCKET *handles() {
		return reinterpret_cast<SOCKET*>(reinterpret_cast<char*>(storage.data()) + offsetof(fd_set, fd_array));
	}
	void add(SOCKET socket) {
		if (!contains(socket))
			handles()[get()->fd_count++] = socket;
	}
	bool contains(SOCKET socket) {
		for (unsigned int i = 0; i < get()->fd_count; i++)
			if (handles()[i] == socket) return true;
		return false;
	}
};

int host_wait_poll(bsdsock_wait *wait, bsdsock_pollfd *fds,
	unsigned int count, int milliseconds, int *error)
{
	native_socket_set reads(count + 1), writes(count), exceptions(count);
	reads.add(wait->reader);
	for (unsigned int i = 0; i < count; i++) {
		fds[i].ready = 0;
		if (fds[i].events & BSDPOLL_READ) reads.add(fds[i].socket);
		if (fds[i].events & BSDPOLL_WRITE) writes.add(fds[i].socket);
		/* Failed nonblocking connects are exceptional on Winsock. */
		if (fds[i].events & (BSDPOLL_EXCEPT | BSDPOLL_WRITE)) exceptions.add(fds[i].socket);
	}
	timeval timeout = { milliseconds / 1000, (milliseconds % 1000) * 1000 };
	int result = select(0, reads.get(), writes.optional(), exceptions.optional(),
		milliseconds < 0 ? NULL : &timeout);
	if (result == SOCKET_ERROR) {
		*error = WSAGetLastError() - WSABASEERR;
		return *error == 4 ? -3 : -1;
	}
	if (reads.contains(wait->reader))
		return -2;
	for (unsigned int i = 0; i < count; i++) {
		if (reads.contains(fds[i].socket)) fds[i].ready |= BSDPOLL_READ;
		if (writes.contains(fds[i].socket)) fds[i].ready |= BSDPOLL_WRITE;
		if (exceptions.contains(fds[i].socket)) {
			int pending = bsdsock_poll_socket_error(fds[i].socket);
			if (pending && (fds[i].events & BSDPOLL_WRITE))
				fds[i].ready |= BSDPOLL_WRITE;
			else if (!pending && (fds[i].events & BSDPOLL_EXCEPT))
				fds[i].ready |= BSDPOLL_EXCEPT;
		}
	}
	return result;
}

uae_u32 host_inet_addr(const char *text)
{
	// Keep the native parser's legacy address syntax and return the numeric
	// value expected by the big-endian Amiga, independent of host byte order.
	return htonl(inet_addr(text));
}

#define GET_STATE_FREE 0
#define GET_STATE_ACTIVE 1
#define GET_STATE_CANCEL 2
#define GET_STATE_FINISHED 3
#define GET_STATE_DONE 4
#define GET_STATE_REALLY_DONE 5

static unsigned int thread_get2 (void *indexp)
{
	int index = *((int*)indexp);
	int wscnt;
	unsigned int result = 0;
	volatile struct threadargs *args;
	uae_u32 name;
	uae_u32 namelen;
	long addrtype;
	char *name_rp;
	SB;
	TrapContext *ctx = NULL;

	while (bsd->hGetEvents[index]) {

		if (WaitForSingleObject(bsd->hGetEvents[index], INFINITE) == WAIT_ABANDONED)
			break;
		if (bsd->hGetEvents[index] == NULL)
			break;

		args = bsd->threadGetargs[index];

		BSDTRACE((_T("tg2 %p,%d,%d:%d -> "), args->sb, index, bsd->threadGetargs_inuse[index], args->wscnt));

		if (bsd->threadGetargs_inuse[index] == GET_STATE_ACTIVE) {
			wscnt = args->wscnt;
			sb = args->sb;

			if (args->args1 == 0) {

				// gethostbyname or gethostbyaddr
				struct hostent *host;
				name = args->args2;
				namelen = args->args3;
				addrtype = args->args4;
				if (addr_valid (_T("thread_get1"), name, 1))
					name_rp = (char*)get_real_address (name);
				else
					name_rp = "";

				BSDTRACE((_T("tg2_0a %d:%d -> "),addrtype,wscnt));
				if (addrtype == -1) {
					host = gethostbyname (name_rp);
				} else {
					host = gethostbyaddr (name_rp, namelen, addrtype);
				}
				BSDTRACE((_T("tg2_0b %d -> "), wscnt));
				if (bsd->threadGetargs_inuse[index] != GET_STATE_CANCEL) {
					// No CTRL-C Signal
					if (host == 0) {
						// Error occurred
						SETERRNO;
						BSDTRACE((_T("tg2_0 failed %d:%d -> "), sb->sb_errno,wscnt));
					} else {
						bsdsocklib_seterrno(ctx, sb, 0);
						memcpy((void*)args->buf, host, sizeof(HOSTENT));
					}
				}

			} else if (args->args1 == 1) {

				// getprotobyname
				struct protoent  *proto;

				name = args->args2;
				if (addr_valid (_T("thread_get2"), name, 1))
					name_rp = (char*)get_real_address (name);
				else
					name_rp = "";
				proto = getprotobyname (name_rp);
				if (bsd->threadGetargs_inuse[index] != GET_STATE_CANCEL) { // No CTRL-C Signal
					if (proto == 0) {
						// Error occurred
						SETERRNO;
						BSDTRACE((_T("tg2_1 failed %d:%d -> "), sb->sb_errno, wscnt));
					} else {
						bsdsocklib_seterrno(ctx, sb, 0);
						memcpy((void*)args->buf, proto, sizeof(struct protoent));
					}
				}

			} else if (args->args1 == 2) {

				// getservbyport and getservbyname
				uae_u32 nameport;
				uae_u32 proto;
				uae_u32 type;
				char *proto_rp = 0;
				struct servent *serv = NULL;

				nameport = args->args2;
				proto = args->args3;
				type = args->args4;

				if (proto) {
					if (addr_valid (_T("thread_get3"), proto, 1))
						proto_rp = (char*)get_real_address (proto);
				}

				if (type) {
					serv = getservbyport(htons((unsigned short)nameport), proto_rp);
				} else {
					if (addr_valid(_T("thread_get4"), nameport, 1)) {
						name_rp = (char*)get_real_address(nameport);
						serv = getservbyname(name_rp, proto_rp);
					}
				}
				if (bsd->threadGetargs_inuse[index] != GET_STATE_CANCEL) {
					// No CTRL-C Signal
					if (serv == 0) {
						// Error occurred
						SETERRNO;
						BSDTRACE((_T("tg2_2 failed %d:%d -> "), sb->sb_errno, wscnt));
					} else {
						bsdsocklib_seterrno(ctx, sb, 0);
						memcpy((void*)args->buf, serv, sizeof (struct servent));
					}
				}
			}

			locksigqueue ();
			bsd->threadGetargs_inuse[index] = GET_STATE_FINISHED;
			unlocksigqueue ();

			SETSIGNAL;

			locksigqueue ();
			bsd->threadGetargs_inuse[index] = GET_STATE_DONE;
			unlocksigqueue ();

			SetEvent(bsd->hGetEvents2[index]);

			BSDTRACE((_T("tg2 done %d:%d\n"), index, wscnt));
		}
	}
	write_log (_T("BSDSOCK: thread_get2 terminated\n"));
	THREADEND(result);
	return result;
}

static unsigned int __stdcall thread_get(void *p)
{
	__try {
		return thread_get2 (p);
	} __except(WIN32_ExceptionFilter(GetExceptionInformation(), GetExceptionCode())) {
	}
	return 0;
}

static int run_get_thread(TrapContext *ctx, SB, struct threadargs *args)
{
	int i;

	sb->eintr = 0;

	locksigqueue ();

	for (i = 0; i < MAX_GET_THREADS; i++)  {
		if (bsd->threadGetargs_inuse[i] == GET_STATE_REALLY_DONE) {
			bsd->threadGetargs_inuse[i] = GET_STATE_FREE;
		}
		if (bsd->hGetThreads[i] && bsd->threadGetargs_inuse[i] == GET_STATE_FREE) {
			break;
		}
	}

	if (i >= MAX_GET_THREADS) {
		for (i = 0; i < MAX_GET_THREADS; i++) {
			if (bsd->hGetThreads[i] == NULL) {
				bsd->threadGetargs_inuse[i] = GET_STATE_FREE;
				bsd->hGetEvents[i] = CreateEvent(NULL,FALSE,FALSE,NULL);
				bsd->hGetEvents2[i] = CreateEvent(NULL,FALSE,FALSE,NULL);
				if (bsd->hGetEvents[i] && bsd->hGetEvents2[i])
					bsd->hGetThreads[i] = THREAD(thread_get, &threadindextable[i]);
				if (bsd->hGetEvents[i] == NULL || bsd->hGetEvents2[i] == NULL || bsd->hGetThreads[i] == NULL) {
					if (bsd->hGetEvents[i])
						CloseHandle (bsd->hGetEvents[i]);
					bsd->hGetEvents[i] = NULL;
					if (bsd->hGetEvents2[i])
						CloseHandle (bsd->hGetEvents2[i]);
					bsd->hGetEvents2[i] = NULL;
					write_log (_T("BSDSOCK: ERROR - Thread/Event creation failed - error code: %d:%d\n"),
						GetLastError(), args->wscnt);
					bsdsocklib_seterrno(ctx, sb, 12); // ENOMEM
					sb->resultval = -1;
					unlocksigqueue ();
					return -1;
				}
				bsdsetpriority (bsd->hGetThreads[i]);
				break;
			}
		}
	}

	if (i >= MAX_GET_THREADS) {
		write_log (_T("BSDSOCK: ERROR - Too many gethostbyname()s:%d\n"), args->wscnt);
		bsdsocklib_seterrno(ctx, sb, 12); // ENOMEM
		sb->resultval = -1;
		unlocksigqueue ();
		return -1;
	} else {
		bsd->threadGetargs[i] = args;
		bsd->threadGetargs_inuse[i] = GET_STATE_ACTIVE;
		ResetEvent(bsd->hGetEvents2[i]);
		SetEvent(bsd->hGetEvents[i]);
	}

	unlocksigqueue ();

	while (bsd->threadGetargs_inuse[i] != GET_STATE_FINISHED && bsd->threadGetargs_inuse[i] != GET_STATE_DONE) {
		WAITSIGNAL;
		locksigqueue ();
		int inuse = bsd->threadGetargs_inuse[i];
		if (sb->eintr == 1 && inuse != GET_STATE_FINISHED && inuse != GET_STATE_DONE)
			bsd->threadGetargs_inuse[i] = GET_STATE_CANCEL;
		unlocksigqueue ();
	}

	if (bsd->threadGetargs_inuse[i] >= GET_STATE_FINISHED)
		WaitForSingleObject(bsd->hGetEvents2[i], INFINITE);

	CANCELSIGNAL;

	return i;
}


static void release_get_thread(int index)
{
	if (index < 0)
		return;
	bsd->threadGetargs_inuse[index] = GET_STATE_REALLY_DONE;
}

void host_gethostbynameaddr (TrapContext *ctx, SB, uae_u32 name, uae_u32 namelen, long addrtype)
{
	static int wscounter;
	HOSTENT *h;
	char *name_rp;
	int tindex;
	struct threadargs args;
	volatile struct threadargs *argsp;
	uae_u32 addr;
	uae_u32 *addr_list[2];
	volatile uae_char *buf;
	unsigned int wMsg = 0;

	//	TCHAR on	= 1;
	//	InternetSetOption(0,INTERNET_OPTION_SETTINGS_CHANGED,&on,strlen(&on));
	//  Do not use:	Causes locks with some machines

	tindex = -1;
	memset(&args, 0, sizeof (args));
	argsp = &args;
	argsp->wscnt = ++wscounter;
	buf = argsp->buf;

	name_rp = "";

	if (addr_valid (_T("host_gethostbynameaddr"), name, 1))
		name_rp = (char*)get_real_address (name);

	if (addrtype == -1) {
		if (ISBSDTRACE) {
			TCHAR *s = au (name_rp);
			BSDTRACE((_T("gethostbyname(%s) -> "),s));
			xfree (s);
		}
		// workaround for numeric host "names"
		if ((addr = inet_addr(name_rp)) != INADDR_NONE) {
			bsdsocklib_seterrno(ctx, sb,0);
			((HOSTENT *)buf)->h_name = name_rp;
			((HOSTENT *)buf)->h_aliases = NULL;
			((HOSTENT *)buf)->h_addrtype = AF_INET;
			((HOSTENT *)buf)->h_length = 4;
			((HOSTENT *)buf)->h_addr_list = (uae_char**)&addr_list;
			addr_list[0] = &addr;
			addr_list[1] = NULL;

			goto kludge;
		}
	} else {
		BSDTRACE((_T("gethostbyaddr(0x%x,0x%x,%ld):%d -> "),name,namelen,addrtype,argsp->wscnt));
	}

	argsp->sb = sb;
	argsp->args1 = 0;
	argsp->args2 = name;
	argsp->args3 = namelen;
	argsp->args4 = addrtype;

	tindex = run_get_thread(ctx, sb, &args);
	if (tindex < 0)
		return;
	buf = argsp->buf;

	if (!sb->sb_errno) {
kludge:
		h = (HOSTENT *)buf;

		if (!bsdsock_copy_hostent(ctx, sb, h->h_name, h->h_aliases,
			h->h_addrtype, h->h_length, h->h_addr_list)) {
			release_get_thread(tindex);
			return;
		}

		if (ISBSDTRACE) {
			TCHAR *s = au (h->h_name);
			BSDTRACE((_T("OK (%s):%d\n"), s, argsp->wscnt));
			xfree (s);
		}

		bsdsocklib_seterrno(ctx, sb, 0);
		bsdsocklib_setherrno(ctx, sb, 0);

	} else {
		BSDTRACE((_T("failed (%d/%d):%d\n"), sb->sb_errno, sb->sb_herrno,argsp->wscnt));
	}

	release_get_thread (tindex);

}

FILE *host_networks_file()
{
	/* Winsock has no getnetbyname/getnetbyaddr. Use the native TCP/IP
	 * networks file and the shared BSD database parser. */
	wchar_t directory[MAX_PATH];
	UINT length = GetSystemDirectoryW(directory, MAX_PATH);
	if (!length || length >= MAX_PATH)
		return NULL;
	std::wstring path = std::wstring(directory) + L"\\drivers\\etc\\networks";
	return _wfopen(path.c_str(), L"r");
}

void host_getprotobyname(TrapContext *ctx, SB, uae_u32 name)
{
	static int wscounter;
	PROTOENT *p;
	char *name_rp;
	int tindex;
	struct threadargs args;
	volatile struct threadargs *argsp;

	memset(&args, 0, sizeof (args));
	argsp = &args;
	argsp->sb = sb;
	argsp->wscnt = ++wscounter;

	name_rp = NULL;
	if (ISBSDTRACE) {
		if (trap_valid_address(ctx, name, 1)) {
			name_rp = trap_get_alloc_string(ctx, name, 256);
		}
	}

	if (ISBSDTRACE) {
		TCHAR *s = au (name_rp ? name_rp : "");
		BSDTRACE((_T("getprotobyname(%s):%d -> "),s, argsp->wscnt));
		xfree (s);
	}

	argsp->args1 = 1;
	argsp->args2 = name;

	tindex = run_get_thread(ctx, sb, &args);
	if (tindex < 0)
		return;

	if (!sb->sb_errno) {
		p = (PROTOENT *)argsp->buf;

		if (!bsdsock_copy_protoent(ctx, sb, p->p_name, p->p_aliases, p->p_proto)) {
			xfree(name_rp);
			release_get_thread(tindex);
			return;
		}

		if (ISBSDTRACE) {
			TCHAR *s = au (p->p_name);
			BSDTRACE((_T("OK (%s, %d):%d\n"), s, p->p_proto, argsp->wscnt));
			xfree (s);
		}
		bsdsocklib_seterrno(ctx, sb,0);

	} else {
		BSDTRACE((_T("failed (%d):%d\n"), sb->sb_errno, argsp->wscnt));
	}

	xfree(name_rp);
	release_get_thread (tindex);
}

void host_getprotobynumber(TrapContext *ctx, SB, uae_u32 name)
{
	bsdsocklib_seterrno(ctx, sb, 1);
}

void host_getservbynameport(TrapContext *ctx, SB, uae_u32 nameport, uae_u32 proto, uae_u32 type)
{
	static int wscounter;
	SERVENT *s;
	TCHAR *name_rp = NULL, *proto_rp = NULL;
	int tindex;
	struct threadargs args;
	volatile struct threadargs *argsp;

	memset(&args, 0, sizeof (args));
	argsp = &args;
	argsp->sb = sb;
	argsp->wscnt = ++wscounter;

	if (proto) {
		if (trap_valid_address(ctx, proto, 1)) {
			uae_char buf[256];
			trap_get_string(ctx, buf, proto, sizeof buf);
			proto_rp = au(buf);
		}
	}

	if (type) {
		BSDTRACE((_T("getservbyport(%d,%s);%d -> "), nameport, proto_rp ? proto_rp : _T("NULL"), argsp->wscnt));
	} else {
		if (trap_valid_address(ctx, nameport, 1)) {
			uae_char buf[256];
			trap_get_string(ctx, buf, nameport, sizeof buf);
			name_rp = au(buf);
		}
		BSDTRACE((_T("getservbyname(%s,%s):%d -> "), name_rp, proto_rp ? proto_rp : _T("NULL"), argsp->wscnt));
	}

	argsp->args1 = 2;
	argsp->args2 = nameport;
	argsp->args3 = proto;
	argsp->args4 = type;

	tindex = run_get_thread(ctx, sb, &args);
	if (tindex < 0)
		return;

	if (!sb->sb_errno) {
		s = (SERVENT *)argsp->buf;

		if (!bsdsock_copy_servent(ctx, sb, s->s_name, s->s_aliases,
			(unsigned short)ntohs(s->s_port), s->s_proto)) {
			release_get_thread(tindex);
			return;
		}

		if (ISBSDTRACE) {
			TCHAR *ss = au(s->s_name);
			BSDTRACE((_T("OK (%s, %d):%d\n"), ss, (unsigned short)htons(s->s_port), argsp->wscnt));
			xfree (ss);
		}

		bsdsocklib_seterrno(ctx, sb, 0);

	} else {
		BSDTRACE((_T("failed (%d):%d\n"),sb->sb_errno, argsp->wscnt));
	}

	release_get_thread (tindex);
}

uae_u32 host_gethostname(TrapContext *ctx, uae_u32 name, uae_u32 namelen)
{
	if (!trap_valid_address(ctx, name, namelen)) {
		return SOCKET_ERROR;
	}
	uae_char buf[256 + 1];
	if (namelen > sizeof(buf) - 1) {
		namelen = sizeof(buf) - 1;
	}
	if (gethostname(buf, namelen) == SOCKET_ERROR) {
		return SOCKET_ERROR;
	}
	trap_put_string(ctx, buf, name, sizeof(buf) - 1);
	return 0;
}

#endif

#endif
