/*
 * UAE - The Un*x Amiga Emulator
 *
 * bsdsocket.library emulation - Unix
 *
 * Copyright 2000-2001 Carl Drougge <carl.drougge@home.se> <bearded@longhaired.org>
 * Copyright 2003-2005 Richard Drummond
 * Copyright 2004      Jeff Shepherd
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */

#ifdef __APPLE__
#define _DARWIN_UNLIMITED_SELECT
#endif
#include "sysconfig.h"
#include "sysdeps.h"

#include <atomic>

#include "options.h"
#include "memory.h"
#include "newcpu.h"
#include "autoconf.h"
#include "traps.h"
#include "threaddep/thread.h"
#include "native2amiga.h"
#include "bsdsocket.h"
#include "bsdsocket_results.h"
#include "bsdsocket_host.h"
#include "bsdsocket_wait.h"
#include "uae.h"

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <poll.h>
#include <sys/ioctl.h>
#ifdef HAVE_SYS_FILIO_H
# include <sys/filio.h>
#endif
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <csignal>
#include <arpa/inet.h>
#include <unistd.h>

#if defined(__HAIKU__)
/* Haiku does not define these obsolete/rare constants */
#ifndef ESOCKTNOSUPPORT
#define ESOCKTNOSUPPORT 44
#endif
#ifndef ETOOMANYREFS
#define ETOOMANYREFS    59
#endif
#ifndef IPPROTO_EGP
#define IPPROTO_EGP     8
#endif
#ifndef IPPROTO_PUP
#define IPPROTO_PUP     12
#endif
#ifndef IPPROTO_IDP
#define IPPROTO_IDP     22
#endif
#ifndef IPPROTO_ENCAP
#define IPPROTO_ENCAP   98
#endif
#ifndef SIOCGIFCONF
#include <sys/sockio.h>
#endif
#endif /* __HAIKU__ */

#include <cstddef>
#include <cstring>
#include <vector>
#include <mutex>
#include <string>
#include <unordered_map>
#include <set>
#include "bsdsocket_netdb.h"
struct bsdsock_host_data {
    uae_sem_t completion;
    uae_sem_t sem;		/* semaphore to notify the socket thread of work */
    uae_thread_id thread;	/* socket thread */
    int  sockabort[2];		/* pipe used to tell the thread to abort a select */
    volatile uae_atomic finished;	/* set by the thread before it signals */
    int action;
    int s;			/* native socket of the call */
    int error;			/* Amiga errno of the finished call, -1 to keep it */
    int herror;			/* Amiga h_errno of the finished lookup */
    uae_u32 name;		/* For gethostbyname */
    uae_u32 a_addrlen;		/* for gethostbyaddr */
    uae_u32 flags;
    void *buf;
    uae_u32 len;
    bool want_peer;		/* recvfrom: remember the sender */
    bool has_peer;		/* sendto: peer is the target; else: the call reported one */
    bsdsock_address peer;	/* for connect and sendto, from accept and recvfrom */
};

struct bsdsock_wait {
	int reader, writer;
};

static std::mutex bsdsock_mutex;
static std::mutex socket_metadata_mutex;
static std::set<SOCKET_TYPE> listening_sockets;
#ifdef __APPLE__
static std::set<SOCKET_TYPE> icmp_datagram_sockets;
#endif

static void set_listener(SOCKET_TYPE socket, bool listening)
{
	std::lock_guard<std::mutex> guard(socket_metadata_mutex);
	if (listening) listening_sockets.insert(socket);
	else listening_sockets.erase(socket);
}

static bool is_listener(SOCKET_TYPE socket)
{
	std::lock_guard<std::mutex> guard(socket_metadata_mutex);
	return listening_sockets.count(socket) != 0;
}

static void forget_socket_metadata(SOCKET_TYPE socket)
{
	std::lock_guard<std::mutex> guard(socket_metadata_mutex);
	listening_sockets.erase(socket);
#ifdef __APPLE__
	icmp_datagram_sockets.erase(socket);
#endif
}

#define close_socket close
#define close_pipe(fd) close(fd)
#define write_pipe(fd, buf, len) write(fd, buf, len)
#define read_pipe(fd, buf, len) read(fd, buf, len)

void clearsockabort (SB);

static void unix_wait_signal(TrapContext *ctx, SB)
{
	/* The signal says little by itself. When a break ends this wait, the
	 * worker's signal can still be on its way and then arrives during a later
	 * call. Wait again unless the worker says that it has finished: blocking
	 * on the semaphore instead would stop the emulation until it has. */
	do {
		waitsig(ctx, sb);
	} while (!sb->eintr && !sb->host->finished);
	/* Do not let the guest reuse its buffers until completion. */
	uae_sem_wait(&sb->host->completion);
	atomic_and(&sb->host->finished, 0);
	/* A worker that was interrupted reports that itself. One that finished
	 * first keeps its result: the data it received or sent, or the socket it
	 * accepted, must reach the guest. It never read the abort request then,
	 * so drop it before it interrupts the next call. */
	if (sb->eintr) {
		clearsockabort(sb);
	}
	cancelsig(ctx, sb);
	/* The worker leaves guest memory alone, so report its error here. This
	 * also replaces the EINTR that waitsig() set for a call that finished. */
	if (sb->host->error >= 0) {
		bsdsocklib_seterrno(ctx, sb, sb->host->error);
	}
}

#define WAITSIGNAL unix_wait_signal(ctx, sb)

#define SETSIGNAL addtosigqueue(sb, 0)

#define SETERRNO    bsdsocklib_seterrno (ctx, sb,mapErrno (errno))
#define SETHERRNO   bsdsocklib_setherrno (ctx, sb, h_errno)


/* BSD-systems don't seem to have MSG_NOSIGNAL..
   @@@ We need to catch SIGPIPE on those systems! (?) */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define S_GL_result(res) sb->resultval = (res)

uae_u32 bsdthr_Accept_2 (SB);
uae_u32 bsdthr_Recv_2 (SB);
uae_u32 bsdthr_blockingstuff (uae_u32 (*tryfunc)(SB), SB);
uae_u32 bsdthr_SendRecvAcceptConnect (uae_u32 (*tryfunc)(SB), SB);
uae_u32 bsdthr_Send_2 (SB);
uae_u32 bsdthr_Connect_2 (SB);
uae_u32 bsdthr_Wait (SB);


/**
 ** Socket Event Monitoring System
 ** Monitors sockets with SO_EVENTMASK set and posts Amiga signals when events occur
 **/

// Entry for a socket being monitored for events
struct socket_event_entry {
	struct socketbase* sb;
	int sd;                    // Amiga socket descriptor (0-based)
	SOCKET_TYPE s;             // Host socket
	int eventmask;             // REP_* flags to monitor
	bool datagram, listening;
	bool connecting;           // True if connect() is in progress
	bool connected;            // True if socket is connected (or connectionless/listener)
	int fired_mask;            // Events that have fired and need re-enabling
};

// Event monitor thread state
struct event_monitor {
	uae_thread_id thread;      // Monitor thread
	std::mutex mutex;          // Protects socket_list
	int wake_pipe[2];          // Pipe to wake thread on changes
	std::atomic<bool> running; // Thread running flag
	std::vector<socket_event_entry> socket_list;  // Sockets to monitor
};

static struct event_monitor* g_event_monitor = nullptr;

/**
 ** Helper functions
 **/

/*
 * Map host errno to amiga errno
 */
static int mapErrno (int e)
{
	switch (e) {
	case EINTR:     e = 4;  break;
	case EDEADLK:       e = 11; break;
	case EAGAIN:        e = 35; break;
	case EINPROGRESS:   e = 36; break;
	case EALREADY:      e = 37; break;
	case ENOTSOCK:      e = 38; break;
	case EDESTADDRREQ:  e = 39; break;
	case EMSGSIZE:      e = 40; break;
	case EPROTOTYPE:    e = 41; break;
	case ENOPROTOOPT:   e = 42; break;
	case EPROTONOSUPPORT:   e = 43; break;
	case ESOCKTNOSUPPORT:   e = 44; break;
	case EOPNOTSUPP:    e = 45; break;
	case EPFNOSUPPORT:  e = 46; break;
	case EAFNOSUPPORT:  e = 47; break;
	case EADDRINUSE:    e = 48; break;
	case EADDRNOTAVAIL: e = 49; break;
	case ENETDOWN:      e = 50; break;
	case ENETUNREACH:   e = 51; break;
	case ENETRESET:     e = 52; break;
	case ECONNABORTED:  e = 53; break;
	case ECONNRESET:    e = 54; break;
	case ENOBUFS:       e = 55; break;
	case EISCONN:       e = 56; break;
	case ENOTCONN:      e = 57; break;
	case ESHUTDOWN:     e = 58; break;
	case ETOOMANYREFS:  e = 59; break;
	case ETIMEDOUT:     e = 60; break;
	case ECONNREFUSED:  e = 61; break;
	case ELOOP:     e = 62; break;
	case ENAMETOOLONG:  e = 63; break;
	default: break;
	}
	return e;
}

/*
 * Map amiga (s|g)etsockopt level into native one
 */
static int mapsockoptlevel (int level)
{
	switch (level) {
	case 0xffff:
		return SOL_SOCKET;
	case 0:
		return IPPROTO_IP;
	case 1:
		return IPPROTO_ICMP;
	case 2:
		return IPPROTO_IGMP;
#ifdef IPPROTO_IPIP
	case 4:
		return IPPROTO_IPIP;
#endif
	case 6:
		return IPPROTO_TCP;
	case 8:
		return IPPROTO_EGP;
	case 12:
		return IPPROTO_PUP;
	case 17:
		return IPPROTO_UDP;
	case 22:
		return IPPROTO_IDP;
#ifdef IPPROTO_TP
	case 29:
		return IPPROTO_TP;
#endif
	case 98:
		return IPPROTO_ENCAP;
	default:
		write_log ("Unknown sockopt level %d\n", level);
		return level;
	}
}

/*
 * Map amiga (s|g)etsockopt optname into native one
 */
static int mapsockoptname (int level, int optname)
{
	switch (level) {

	case SOL_SOCKET:
		switch (optname) {
		case 0x0001:
			return SO_DEBUG;
		case 0x0002:
			return SO_ACCEPTCONN;
		case 0x0004:
			return SO_REUSEADDR;
		case 0x0008:
			return SO_KEEPALIVE;
		case 0x0010:
			return SO_DONTROUTE;
		case 0x0020:
			return SO_BROADCAST;
#ifdef SO_USELOOPBACK
		case 0x0040:
			return SO_USELOOPBACK;
#endif
		case 0x0080:
			return SO_LINGER;
		case 0x0100:
			return SO_OOBINLINE;
#ifdef SO_REUSEPORT
		case 0x0200:
			return SO_REUSEPORT;
#endif
		case 0x1001:
			return SO_SNDBUF;
		case 0x1002:
			return SO_RCVBUF;
		case 0x1003:
			return SO_SNDLOWAT;
		case 0x1004:
			return SO_RCVLOWAT;
		case 0x1005:
			return SO_SNDTIMEO;
		case 0x1006:
			return SO_RCVTIMEO;
		case 0x1007:
			return SO_ERROR;
		case 0x1008:
			return SO_TYPE;

		default:
			write_log("Invalid setsockopt option 0x%x for level %d\n",
					  optname, level);
			return -1;
		}
		break;

	case IPPROTO_IP:
		switch (optname) {
		case 1:
			return IP_OPTIONS;
		case 2:
			return IP_HDRINCL;
		case 3:
			return IP_TOS;
		case 4:
			return IP_TTL;
		case 5:
			return IP_RECVOPTS;
		case 6:
			return IP_RECVRETOPTS;
		case 8:
			return IP_RETOPTS;
		case 9:
			return IP_MULTICAST_IF;
		case 10:
			return IP_MULTICAST_TTL;
		case 11:
			return IP_MULTICAST_LOOP;
		case 12:
			return IP_ADD_MEMBERSHIP;
		case 13:
			return IP_DROP_MEMBERSHIP;

		default:
			write_log("Invalid setsockopt option 0x%x for level %d\n",
					  optname, level);
			return -1;
		}
		break;

	case IPPROTO_TCP:
		switch (optname) {
		case 1:
			return TCP_NODELAY;
		case 2:
			return TCP_MAXSEG;

		default:
			write_log("Invalid setsockopt option 0x%x for level %d\n",
					  optname, level);
			return -1;
		}
		break;

	default:
		write_log("Unknown level %d\n", level);
		return -1;
	}
}

/**
 ** Socket Event Monitoring Functions
 **/

static void refresh_socket_state(socket_event_entry &entry)
{
	int type = 0;
	socklen_t size = sizeof(type);
	getsockopt(entry.s, SOL_SOCKET, SO_TYPE, &type, &size);
	entry.datagram = type == SOCK_DGRAM;
	/* Darwin does not implement SO_ACCEPTCONN. Track successful listen calls. */
	entry.listening = is_listener(entry.s);
	sockaddr_in peer = {};
	size = sizeof(peer);
	entry.connected = getpeername(entry.s, (sockaddr*)&peer, &size) == 0;
}

static void event_monitor_thread(void *data)
{
	event_monitor *monitor = (event_monitor*)data;
	bsdsock_wait wait = { monitor->wake_pipe[0], monitor->wake_pipe[1] };
	while (monitor->running) {
		std::vector<bsdsock_pollfd> fds;
		std::vector<socket_event_entry> watched;
		{
			std::lock_guard<std::mutex> guard(monitor->mutex);
			for (const socket_event_entry &entry : monitor->socket_list) {
				int active = entry.eventmask & ~entry.fired_mask;
				unsigned int events = 0;
				if (entry.listening) {
					if (active & REP_ACCEPT) events |= BSDPOLL_READ;
				} else if (!entry.connecting && (entry.connected || entry.datagram)) {
					if ((active & REP_READ) || (!entry.datagram && (active & REP_CLOSE)))
						events |= BSDPOLL_READ;
					if (active & REP_WRITE) events |= BSDPOLL_WRITE;
				}
				if (entry.connecting && (active & (REP_CONNECT | REP_ERROR | REP_WRITE)))
					events |= BSDPOLL_WRITE;
				if (active & REP_OOB) events |= BSDPOLL_EXCEPT;
				if (events) {
					fds.push_back({ entry.s, events, 0, entry.sd });
					watched.push_back(entry);
				}
			}
		}
		int error = 0;
		int result = host_wait_poll(&wait, fds.data(), (unsigned int)fds.size(), 1000, &error);
		if (result == -2) {
			char bytes[256];
			while (read(monitor->wake_pipe[0], bytes, sizeof(bytes)) > 0) {}
			continue;
		}
		if (result <= 0)
			continue;
		std::unique_lock<std::mutex> guard(monitor->mutex);
		for (unsigned int i = 0; i < watched.size(); i++) {
			for (socket_event_entry &entry : monitor->socket_list) {
				if (entry.sb != watched[i].sb || entry.sd != watched[i].sd || entry.s != watched[i].s)
					continue;
				int active = entry.eventmask & ~entry.fired_mask;
				int events = 0;
				if (fds[i].ready & BSDPOLL_READ) {
					if (entry.listening) {
						events |= REP_ACCEPT;
					} else if (entry.datagram) {
						/* An empty datagram is readable, not a stream EOF. */
						events |= REP_READ;
					} else {
						char byte;
						int peek = recv(entry.s, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
						if (peek >= 0) events |= REP_READ;
						if (peek == 0) events |= REP_CLOSE;
					}
				}
				if (fds[i].ready & BSDPOLL_WRITE) {
					if (entry.connecting) {
						int error = bsdsock_poll_socket_error(entry.s);
						entry.connecting = false;
						entry.connected = !error;
						events |= REP_CONNECT;
						if (error) events |= REP_ERROR;
					}
					if (entry.connected || entry.datagram) events |= REP_WRITE;
				}
				if (fds[i].ready & BSDPOLL_EXCEPT) events |= REP_OOB;
				events &= active;
				if (events) {
					bsdsock_post_event(entry.sb, entry.sd, events);
					entry.fired_mask |= events;
				}
				break;
			}
		}
		guard.unlock();
		Sleep(10);
	}
}

// Start the event monitor thread
static bool start_event_monitor()
{
	if (g_event_monitor) {
		return true; // Already running
	}

	g_event_monitor = new event_monitor();
	if (!g_event_monitor) {
		write_log("BSDSOCK: Failed to allocate event monitor\n");
		return false;
	}

	// Create wake pipe
	if (pipe(g_event_monitor->wake_pipe) < 0) {
		write_log("BSDSOCK: Failed to create wake pipe: %d\n", errno);
		delete g_event_monitor;
		g_event_monitor = nullptr;
		return false;
	}

	fcntl(g_event_monitor->wake_pipe[0], F_SETFL, O_NONBLOCK);
	fcntl(g_event_monitor->wake_pipe[1], F_SETFL, O_NONBLOCK);

	// Initialize state
	g_event_monitor->running = true;
	g_event_monitor->socket_list.clear();

	// Start thread
	if (!uae_start_thread("bsdsock_event_monitor", event_monitor_thread, g_event_monitor, &g_event_monitor->thread)) {
		write_log("BSDSOCK: Failed to start event monitor thread\n");
		close_pipe(g_event_monitor->wake_pipe[0]);
		close_pipe(g_event_monitor->wake_pipe[1]);
		delete g_event_monitor;
		g_event_monitor = nullptr;
		return false;
	}

	write_log("BSDSOCK: Event monitor started\n");
	return true;
}

// Stop the event monitor thread
static void stop_event_monitor()
{
	if (!g_event_monitor) {
		return;
	}

	write_log("BSDSOCK: Stopping event monitor\n");

	// Signal thread to stop
	g_event_monitor->running = false;

	// Wake up the thread
	char wake = 1;
	write_pipe(g_event_monitor->wake_pipe[1], &wake, 1);

	// Wait for thread to exit
	uae_wait_thread(g_event_monitor->thread);

	// Cleanup
	close_pipe(g_event_monitor->wake_pipe[0]);
	close_pipe(g_event_monitor->wake_pipe[1]);
	delete g_event_monitor;
	g_event_monitor = nullptr;

	write_log("BSDSOCK: Event monitor stopped\n");
}

// Register a socket for event monitoring
static void register_socket_events(struct socketbase* sb, int sd, SOCKET_TYPE s, int eventmask)
{
	if (!g_event_monitor) {
		if (!start_event_monitor()) {
			write_log("BSDSOCK: Failed to start event monitor for socket %d\n", sd);
			return;
		}
	}

	g_event_monitor->mutex.lock();

	// Check if socket already registered
	bool found = false;
	for (auto& entry : g_event_monitor->socket_list) {
		if (entry.sb == sb && entry.sd == sd) {
			// Update existing entry
			entry.eventmask = eventmask;
			entry.fired_mask &= eventmask;
			refresh_socket_state(entry);
			found = true;
			BSDTRACE((_T("BSDSOCK: Updated event mask 0x%x for socket %d\n"), eventmask, sd));
			break;
		}
	}

	if (!found) {
		// Add new entry
		socket_event_entry entry;
		entry.sb = sb;
		entry.sd = sd;
		entry.s = s;
		entry.eventmask = eventmask;
		entry.connecting = false;
		refresh_socket_state(entry);
		entry.fired_mask = 0;
		g_event_monitor->socket_list.push_back(entry);

		BSDTRACE((_T("BSDSOCK: Registered socket %d (native %d) for event monitoring (mask 0x%x)\n"), sd, s, eventmask));
	}

	// Wake up monitor thread to rebuild fd_sets
	char wake = 1;
	write_pipe(g_event_monitor->wake_pipe[1], &wake, 1);

	g_event_monitor->mutex.unlock();
}

// Unregister a socket from event monitoring
static void unregister_socket_events(struct socketbase* sb, int sd)
{
	if (!g_event_monitor) {
		return;
	}

	g_event_monitor->mutex.lock();

	// Remove socket from list
	auto it = g_event_monitor->socket_list.begin();
	while (it != g_event_monitor->socket_list.end()) {
		if (it->sb == sb && it->sd == sd) {
			it = g_event_monitor->socket_list.erase(it);
			BSDTRACE((_T("BSDSOCK: Unregistered socket %d from event monitoring\n"), sd));
		} else {
			++it;
		}
	}

	// Wake up monitor thread
	char wake = 1;
	write_pipe(g_event_monitor->wake_pipe[1], &wake, 1);

	g_event_monitor->mutex.unlock();
}

// Unregister all sockets for a socketbase (called during cleanup)
static void unregister_all_socket_events(struct socketbase* sb)
{
	if (!g_event_monitor) {
		return;
	}

	g_event_monitor->mutex.lock();

	bool removed = false;
	auto it = g_event_monitor->socket_list.begin();
	while (it != g_event_monitor->socket_list.end()) {
		if (it->sb == sb) {
			it = g_event_monitor->socket_list.erase(it);
			removed = true;
		} else {
			++it;
		}
	}

	if (removed) {
		char wake = 1;
		write_pipe(g_event_monitor->wake_pipe[1], &wake, 1);
	}

	g_event_monitor->mutex.unlock();
}

// Set the connecting state for a socket
static void set_socket_connecting(struct socketbase* sb, int sd, bool connecting)
{
	if (!g_event_monitor) return;

	g_event_monitor->mutex.lock();
	for (auto& entry : g_event_monitor->socket_list) {
		if (entry.sb == sb && entry.sd == sd) {
			entry.connecting = connecting;
			BSDTRACE((_T("BSDSOCK: Socket %d connecting state set to %d\n"), sd, connecting));
			break;
		}
	}
	// Wake up monitor to update handling
	if (g_event_monitor->wake_pipe[1] != -1) {
		char b = 1;
		write_pipe(g_event_monitor->wake_pipe[1], &b, 1);
	}
	g_event_monitor->mutex.unlock();
}

// Re-enable specific events for a socket (called by IO functions)
static void socket_reenable_events(struct socketbase* sb, int sd, int events)
{
	if (!g_event_monitor) return;

	g_event_monitor->mutex.lock();
	for (auto& entry : g_event_monitor->socket_list) {
		if (entry.sb == sb && entry.sd == sd) {
			if (entry.fired_mask & events) {
				entry.fired_mask &= ~events;
				BSDTRACE((_T("BSDSOCK: Re-enabled events 0x%x for socket %d\n"), events, sd));
				// Wake up monitor to check this socket again
				if (g_event_monitor->wake_pipe[1] != -1) {
					char b = 1;
					write_pipe(g_event_monitor->wake_pipe[1], &b, 1);
				}
			}
			break;
		}
	}
	g_event_monitor->mutex.unlock();
}

/*
 * The socket thread must not use the trap context or the descriptor table:
 * both belong to the trap handler that waits for it, and allocating a
 * descriptor can call into the guest. It gets the address for connect() and
 * sendto() in host->peer and leaves the one from accept() and recvfrom()
 * there. The trap handler copies it from and to guest memory.
 */
static void peer_to_native(SB, struct sockaddr_in *addr)
{
	const bsdsock_address *value = &sb->host->peer;
	addr->sin_family = value->family == 2 ? AF_INET : value->family;
	addr->sin_port = htons(value->port);
	addr->sin_addr.s_addr = htonl(value->address);
}

static void peer_from_native(SB, const struct sockaddr_in *addr, socklen_t length)
{
	sb->host->has_peer = length != 0;
	sb->host->peer.address = ntohl(addr->sin_addr.s_addr);
	sb->host->peer.port = ntohs(addr->sin_port);
	sb->host->peer.family = (uae_u8)(addr->sin_family == AF_INET ? 2 : addr->sin_family);
}

static void peer_to_guest(TrapContext *ctx, SB, uae_u32 address, uae_u32 length_address,
	uae_u32 capacity)
{
	if (!address) {
		return;
	}
	if (!sb->host->has_peer) {
		/* The host reported none, as for a connected stream socket. */
		trap_put_long(ctx, length_address, 0);
	} else if (bsdsock_write_address(ctx, sb, address, capacity, &sb->host->peer)) {
		trap_put_long(ctx, length_address, 16);
	}
}

static int copysockaddr_n2a(TrapContext *ctx, SB, uae_u32 address,
	const struct sockaddr_in *addr, unsigned int capacity)
{
	bsdsock_address value = { ntohl(addr->sin_addr.s_addr), ntohs(addr->sin_port),
		(uae_u8)(addr->sin_family == AF_INET ? 2 : addr->sin_family) };
	return bsdsock_write_address(ctx, sb, address, capacity, &value) ? 0 : 1;
}

/*
 * Host-side copy of a gethostby*() result. The socket thread does the
 * lookup and saves the result here; host_gethostbynameaddr() then builds
 * the Amiga hostent in the trap context, because allocating Amiga memory
 * needs a trap context.
 */
struct unix_hostent_copy {
	int addrtype;
	int length;
	std::string name;
	std::vector<std::string> aliases;
	std::vector<std::string> addrs;
};

static std::mutex hostent_copy_mutex;
static std::unordered_map<struct socketbase*, unix_hostent_copy> hostent_copies;

static void save_hostent(SB, const struct hostent* hostent)
{
	unix_hostent_copy h;
	int i;

	h.addrtype = hostent->h_addrtype;
	h.length = hostent->h_length;
	if (hostent->h_name != NULL)
		h.name = hostent->h_name;
	if (hostent->h_aliases != NULL)
		for (i = 0; hostent->h_aliases[i]; i++)
			h.aliases.push_back(hostent->h_aliases[i]);
	if (hostent->h_addr_list != NULL)
		for (i = 0; hostent->h_addr_list[i]; i++)
			h.addrs.push_back(std::string(hostent->h_addr_list[i], hostent->h_length));

	std::lock_guard<std::mutex> lock(hostent_copy_mutex);
	hostent_copies[sb] = std::move(h);
}

static bool take_hostent(SB, unix_hostent_copy* h)
{
	std::lock_guard<std::mutex> lock(hostent_copy_mutex);
	auto it = hostent_copies.find(sb);
	if (it == hostent_copies.end())
		return false;
	*h = std::move(it->second);
	hostent_copies.erase(it);
	return true;
}

static void drop_hostent(SB)
{
	std::lock_guard<std::mutex> lock(hostent_copy_mutex);
	hostent_copies.erase(sb);
}

/*
 * Copy a hostent object from native space to amiga space
 */
static void copyHostent(TrapContext *ctx, const unix_hostent_copy *hostent, SB)
{
	std::vector<const char*> aliases, addresses;
	for (const std::string &alias : hostent->aliases) {
		aliases.push_back(alias.c_str());
	}
	for (const std::string &address : hostent->addrs) {
		addresses.push_back(address.data());
	}
	aliases.push_back(NULL);
	addresses.push_back(NULL);
	bsdsock_copy_hostent(ctx, sb, hostent->name.c_str(), aliases.data(),
		hostent->addrtype, hostent->length, addresses.data());
}

static void copyProtoent(TrapContext *ctx, SB, const struct protoent *p)
{
	bsdsock_copy_protoent(ctx, sb, p->p_name, p->p_aliases, p->p_proto);
}

/* Returns the native socket. host_accept() gives it a descriptor. */
uae_u32 bsdthr_Accept_2 (SB)
{
	struct sockaddr_in addr{};
	socklen_t hlen = sizeof (struct sockaddr_in);
	int s = accept (sb->host->s, (struct sockaddr *)&addr, &hlen);

	if (s >= 0) {
		peer_from_native(sb, &addr, hlen);
	}
	return s;
}

uae_u32 bsdthr_Recv_2 (SB)
{
	int foo;
	int socktype = 0;
	socklen_t optlen = sizeof(socktype);
	getsockopt(sb->host->s, SOL_SOCKET, SO_TYPE, (char*)&socktype, &optlen);
	int retries = (socktype == SOCK_RAW) ? 5 : 1;
	if (!sb->host->want_peer) {
		ssize_t n;
		do {
			n = recv(sb->host->s, (char*)sb->host->buf, sb->host->len, sb->host->flags /*| MSG_NOSIGNAL*/);
			foo = (int)n;
			if (foo >= 0) break;
		} while (errno == EINTR && --retries > 0);
	} else {
		struct sockaddr_in addr{};
		socklen_t l = sizeof(struct sockaddr_in);
		ssize_t n;

		do {
			n = recvfrom(sb->host->s, (char*)sb->host->buf, sb->host->len, sb->host->flags | MSG_NOSIGNAL, (struct sockaddr *)&addr, &l);
			foo = (int)n;
			if (foo >= 0) {
				peer_from_native(sb, &addr, l);
				break;
			}
		} while (errno == EINTR && --retries > 0);
	}
	return foo;
}

uae_u32 bsdthr_Send_2 (SB)
{
	if (!sb->host->has_peer) {
		ssize_t n;
		n = send (sb->host->s, (const char*)sb->host->buf, sb->host->len, sb->host->flags | MSG_NOSIGNAL);
		return (int)n;
	} else {
		struct sockaddr_in addr{};
		int l = sizeof (struct sockaddr_in);
		ssize_t n;
		peer_to_native(sb, &addr);
		n = sendto (sb->host->s, (const char*)sb->host->buf, sb->host->len, sb->host->flags | MSG_NOSIGNAL, (struct sockaddr *)&addr, l);
		return (int)n;
	}
}

uae_u32 bsdthr_Connect_2 (SB)
{
	if (sb->host->action == 1) {
		struct sockaddr_in addr{};
		int len = sizeof (struct sockaddr_in);
		int retval;
		peer_to_native(sb, &addr);
		retval = connect (sb->host->s, (struct sockaddr *)&addr, len);
		/* Hack: I need to set the action to something other than
		 * 1 but I know action == 2 does the correct thing
		 */
		sb->host->action = 2;
		if (retval == 0) {
			 errno = 0;
		}
		return retval;
	} else {
		int foo;
		socklen_t bar;
		bar = sizeof (foo);
		if (getsockopt (sb->host->s, SOL_SOCKET, SO_ERROR, (char*)&foo, &bar) == 0) {
			errno = foo;
			return (foo == 0) ? 0 : -1;
		}
		return -1;
	}
}

uae_u32 bsdthr_SendRecvAcceptConnect (uae_u32 (*tryfunc)(SB), SB)
{
	return bsdthr_blockingstuff (tryfunc, sb);
}

uae_u32 bsdthr_blockingstuff(uae_u32(*tryfunc)(SB), SB)
{
	long flags = fcntl(sb->host->s, F_GETFL);
	if (flags < 0)
		return -1;
	bool blocking = !(flags & O_NONBLOCK);
	if (fcntl(sb->host->s, F_SETFL, flags | O_NONBLOCK) < 0)
		return -1;
	struct timeval timeout = {};
	socklen_t length = sizeof(timeout);
	bool reading = sb->host->action == 3 || sb->host->action == 6;
	getsockopt(sb->host->s, SOL_SOCKET, reading ? SO_RCVTIMEO : SO_SNDTIMEO,
		&timeout, &length);
	uae_s64 duration = (uae_s64)timeout.tv_sec * 1000000 + timeout.tv_usec;
	bsdsock_deadline deadline(duration ? duration : -1);
	bsdsock_wait wait = { sb->host->sockabort[0], sb->host->sockabort[1] };
	bsdsock_pollfd fd = { sb->host->s, reading ? BSDPOLL_READ : BSDPOLL_WRITE, 0, 0 };
	int result, saved_errno;
	for (;;) {
		result = tryfunc(sb);
		saved_errno = errno;
		if (result >= 0 || !blocking)
			break;
		if (saved_errno == EINTR)
			continue;
		if (saved_errno != EAGAIN && saved_errno != EWOULDBLOCK && saved_errno != EINPROGRESS)
			break;
		int error = 0;
		int ready = bsdsock_wait_until(&wait, &fd, 1, deadline, &error);
		if (ready > 0)
			continue;
		result = -1;
		if (ready == -2) {
			clearsockabort(sb);
			saved_errno = EINTR;
		} else {
			saved_errno = ready == 0 ? EWOULDBLOCK : errno;
		}
		break;
	}
	fcntl(sb->host->s, F_SETFL, flags);
	errno = saved_errno;
	return result;
}

static void bsdlib_threadfunc(void* arg)
{
	auto* sb = (struct socketbase*)arg;

	while (1) {
		uae_sem_wait(&sb->host->sem);

		/* The trap handler that waits for this reports the errors. */
		sb->host->error = -1;
		sb->host->herror = 0;

		switch (sb->host->action) {
		case 0:       /* kill thread (CloseLibrary) */

			uae_sem_destroy(&sb->host->sem);
			return;

		case 1:       /* Connect */
			sb->resultval = bsdthr_SendRecvAcceptConnect(bsdthr_Connect_2, sb);
			sb->host->error = (int)sb->resultval < 0 ? mapErrno(errno) : 0;
			break;

			/* @@@ Should check (from|to)len so it's 16.. */
		case 2:       /* Send[to] */
			sb->resultval = bsdthr_SendRecvAcceptConnect(bsdthr_Send_2, sb);
			sb->host->error = (int)sb->resultval < 0 ? mapErrno(errno) : 0;
			break;

		case 3:       /* Recv[from] */
			sb->resultval = bsdthr_SendRecvAcceptConnect(bsdthr_Recv_2, sb);
			sb->host->error = (int)sb->resultval < 0 ? mapErrno(errno) : 0;
			break;

		case 4: {     /* Gethostbyname */
#if defined(__linux__)
			struct hostent hent, *tmphostent = nullptr;
			char buf[1024];
			int herr, ret;
			ret = gethostbyname_r((char*)get_real_address(sb->host->name), &hent, buf, sizeof(buf), &tmphostent, &herr);
			if (ret == 0 && tmphostent) {
				save_hostent(sb, tmphostent);
			} else {
				sb->host->herror = herr;
				sb->host->error = mapErrno(errno);
			}
#else
			std::lock_guard<std::mutex> lock(bsdsock_mutex);
			struct hostent* tmphostent = gethostbyname((char*)get_real_address(sb->host->name));
			if (tmphostent) {
				save_hostent(sb, tmphostent);
			} else {
				sb->host->herror = h_errno;
				sb->host->error = mapErrno(errno);
			}
#endif
			break;
		}

		case 6:       /* Accept */
			sb->resultval = bsdthr_SendRecvAcceptConnect(bsdthr_Accept_2, sb);
			if ((int)sb->resultval < 0) {
				sb->host->error = mapErrno(errno);
			}
			break;

		case 7: {
#if defined(__linux__)
			struct hostent hent, *tmphostent = nullptr;
			char buf[1024];
			int herr, ret;
			ret = gethostbyaddr_r((char*)get_real_address(sb->host->name), sb->host->a_addrlen, sb->host->flags, &hent, buf, sizeof(buf), &tmphostent, &herr);
			if (ret == 0 && tmphostent) {
				save_hostent(sb, tmphostent);
			} else {
				sb->host->herror = herr;
				sb->host->error = mapErrno(errno);
			}
#else
			std::lock_guard<std::mutex> lock(bsdsock_mutex);
			struct hostent* tmphostent = gethostbyaddr((const char*)get_real_address(sb->host->name), sb->host->a_addrlen, sb->host->flags);
			if (tmphostent) {
				save_hostent(sb, tmphostent);
			} else {
				sb->host->herror = h_errno;
				sb->host->error = mapErrno(errno);
			}
#endif
			break;
		}
		}
		atomic_or(&sb->host->finished, 1);
		SETSIGNAL;
		uae_sem_post(&sb->host->completion);
	}
	return;
}

void clearsockabort(SB)
{
	int chr;

	while (read_pipe(sb->host->sockabort[0], &chr, sizeof(chr)) >= 0) {
	}
}

int init_socket_layer(void)
{
	int result = 0;

	if (currprefs.socket_emu) {
		return 1;
	}

	return result;
}

void deinit_socket_layer(void)
{
	stop_event_monitor();
}

bool host_sbresize(SB, int size)
{
	return true;
}

int host_sbinit (TrapContext *ctx, SB)
{
	sb->host = xcalloc(bsdsock_host_data, 1);
	if (!sb->host)
		return 0;
	if (pipe (sb->host->sockabort) < 0) {
		xfree(sb->host);
		sb->host = NULL;
		return 0;
	}

	if (fcntl (sb->host->sockabort[0], F_SETFL, O_NONBLOCK) < 0) {
		write_log ("Set nonblock failed %d\n", errno);
	}

	uae_sem_init (&sb->host->sem, 0, 0);
	uae_sem_init (&sb->host->completion, 0, 0);

	/* @@@ The thread should be PTHREAD_CREATE_DETACHED */
	if (uae_start_thread ("bsdsocket", bsdlib_threadfunc, (void *)sb, &sb->host->thread) == BAD_THREAD) {
		write_log ("BSDSOCK: Failed to create thread.\n");
		uae_sem_destroy (&sb->host->sem);
		uae_sem_destroy (&sb->host->completion);
		close_pipe (sb->host->sockabort[0]);
		close_pipe (sb->host->sockabort[1]);
		xfree(sb->host);
		sb->host = NULL;
		return 0;
	}
	return 1;
}

void host_closesocketquick (int s)
{
	bsdsock_forget_socket_error(s);
	forget_socket_metadata(s);
	struct linger l{};
	l.l_onoff = 0;
	l.l_linger = 0;
	if(s != -1) {
		setsockopt (s, SOL_SOCKET, SO_LINGER, (const char*)&l, sizeof(l));
		close_socket (s);
	}
}

void host_sbcleanup (SB)
{
	int i;

	if (!sb) {
		return;
	}

	unregister_all_socket_events(sb);

	uae_thread_id thread = sb->host->thread;
	/* Abort any pending blocking operation BEFORE closing the pipe.
	 * Without this, a connect() blocked in select() inside bsdthr_blockingstuff
	 * will never see the wakeup and the thread hangs forever. */
	sb->host->action = 0;
	sockabort(sb);           /* unblocks any select() waiting on sockabort[0] */
	uae_sem_post(&sb->host->sem);  /* wakes thread if blocked on semaphore instead */

	uae_wait_thread(thread);
	uae_sem_destroy(&sb->host->completion);
	close_pipe(sb->host->sockabort[0]);
	close_pipe(sb->host->sockabort[1]);
	drop_hostent(sb);
	xfree(sb->host);
	sb->host = NULL;
}

void host_sbreset (void)
{
	stop_event_monitor();
}

void sockabort (SB)
{
	int chr = 1;
	if (write_pipe (sb->host->sockabort[1], &chr, sizeof (chr)) != sizeof (chr)) {
		write_log("sockabort - did not write %zd bytes\n", sizeof(chr));
	}
}

int host_socket(TrapContext *ctx, SB, int af, int type, int protocol)
{
    int sd;
    int s;
#if defined(__HAIKU__)
    /* On Haiku AF_INET=1, but Amiga/BSD use AF_INET=2. Translate. */
	if (af == 2) af = AF_INET;
#endif

	write_log("socket(%s,%s,%d) -> ",af == AF_INET ? "AF_INET" : "AF_other",
	       type == SOCK_STREAM ? "SOCK_STREAM" : type == SOCK_DGRAM ?
	       "SOCK_DGRAM " : type == SOCK_RAW ? "SOCK_RAW" : "SOCK_other", protocol);

	s = socket(af, type, protocol);
#ifdef __APPLE__
	/* Darwin permits unprivileged ICMP datagram sockets. Their received
	 * packets include the IPv4 header expected by Amiga raw ICMP clients. */
	bool icmp_datagram = false;
	if (s == -1 && (errno == EPERM || errno == EACCES) &&
		af == AF_INET && type == SOCK_RAW && protocol == IPPROTO_ICMP) {
		s = socket(af, SOCK_DGRAM, protocol);
		icmp_datagram = s != -1;
	}
#endif
	if (s == -1) {
		SETERRNO;
		write_log("failed (%d)\n", sb->sb_errno);
		return -1;
	} else {
		int arg = 1;
		sd = getsd (ctx, sb, s);
		if (sd == -1) {
			write_log("host_socket: descriptor table full, closing socket %d\n", s);
			close(s);
			return -1;
		}
		setsockopt (s, SOL_SOCKET, SO_REUSEADDR, (const char*)&arg, sizeof(arg));
	}
#ifdef __APPLE__
	if (icmp_datagram) {
		std::lock_guard<std::mutex> guard(socket_metadata_mutex);
		icmp_datagram_sockets.insert(s);
	}
#endif

	sb->ftable[sd-1] = SF_BLOCKING | (type == SOCK_DGRAM ? SF_DGRAM : 0);
	write_log("socket returns Amiga %d, NativeSide %d\n", sd - 1, s);
	return sd - 1;
}

int host_socket_address(TrapContext *ctx, SB, SOCKET_TYPE s,
	bsdsock_address *value, bsdsock_address_operation operation)
{
	struct sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_port = htons(value->port);
	address.sin_addr.s_addr = htonl(value->address);
	socklen_t length = sizeof(address);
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
	int s;
	uae_u32 success = -1;

	write_log("listen(%d,%d) -> ", sd, backlog);
	s = getsock(ctx, sb, sd + 1);

	if (s == -1) {
		bsdsocklib_seterrno (ctx, sb, 9);
		return -1;
	}

	if ((success = listen (s, backlog)) != 0) {
		SETERRNO;
		write_log("failed (%d)\n", sb->sb_errno);
	} else {
		write_log("OK\n");
	}
	if (!success)
		set_listener(s, true);
	if (!success && (sb->ftable[sd] & REP_ALL))
		register_socket_events(sb, sd, s, sb->ftable[sd] & REP_ALL);
	return success;
}

void host_accept(TrapContext *ctx, SB, uae_u32 sd, uae_u32 name, uae_u32 namelen)
{
	uae_u32 capacity;

	sb->resultval = -1;
	sb->host->s = getsock(ctx, sb, sd + 1);
	if (sb->host->s == -1) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return;
	}
	if (!bsdsock_address_buffer(ctx, sb, name, namelen, &capacity)) {
		return;
	}

	write_log("accept(%d, %x, %x)\n", sb->host->s, name, namelen);
	sb->host->action    = 6;

	uae_sem_post (&sb->host->sem);

	WAITSIGNAL;

	if ((int)sb->resultval >= 0) {
		/* The worker returns the native socket. */
		int s = sb->resultval;
		int s2 = getsd (ctx, sb, s);

		sb->resultval = -1;
		if (s2 == -1) {
			write_log("accept: descriptor table full, closing accepted socket %d\n", s);
			close(s);
			bsdsocklib_seterrno (ctx, sb, 24); /* EMFILE */
			return;
		}
		sb->ftable[s2-1] = sb->ftable[sd] & ~(REP_ALL | SET_ALL | SF_BLOCKINGINPROGRESS); /* new socket inherits the old socket's properties */
		/* That includes its blocking mode, which not every host passes on. */
		int flags = fcntl (s, F_GETFL);
		if (flags != -1) {
			fcntl (s, F_SETFL, (sb->ftable[sd] & SF_BLOCKING) ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
		}
		peer_to_guest(ctx, sb, name, namelen, capacity);
		sb->resultval = s2 - 1;
	}
	write_log("Accept returns %d\n", sb->resultval);

	// Implicitly re-enable REP_ACCEPT
	if (sb->resultval >= 0) {
		socket_reenable_events(sb, sd, REP_ACCEPT);
	}
}

void host_connect(TrapContext *ctx, SB, uae_u32 sd, uae_u32 name, uae_u32 namelen)
{
	SOCKET s;

	sb->resultval = -1;
	s = getsock(ctx, sb, sd + 1);
	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return;
	}
	if (!bsdsock_read_address(ctx, sb, name, namelen, &sb->host->peer)) {
		return;
	}

	sb->host->s = s;
	sb->host->action    = 1;

	/* A fresh Linux TCP socket already polls as hung up. Do not
	 * monitor completion until the worker has started connect(). */
	set_socket_connecting(sb, sd, false);
	socket_reenable_events(sb, sd, REP_CONNECT | REP_WRITE | REP_ERROR);

	uae_sem_post (&sb->host->sem);

	WAITSIGNAL;

	if (sb->resultval < 0 && sb->sb_errno == 36) {
		set_socket_connecting(sb, sd, true);
	} else if (sb->resultval == 0 && (sb->ftable[sd] & REP_ALL)) {
		register_socket_events(sb, sd, s, sb->ftable[sd] & REP_ALL);
		bsdsock_post_event(sb, sd, REP_CONNECT);
	}
}

void host_sendto (TrapContext *ctx, SB, uae_u32 sd, uae_u32 msg, uae_u8 *hmsg, uae_u32 len, uae_u32 flags, uae_u32 to, uae_u32 tolen)
{
	SOCKET s;
	char *realpt;

	sb->resultval = -1;
	s = getsock(ctx, sb, sd + 1);
	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return;
	}
	if (hmsg == NULL) {
		if (!addr_valid (_T("host_sendto1"), msg, 4)) {
			bsdsocklib_seterrno (ctx, sb, 14); /* EFAULT */
			return;
		}
		realpt = (char*)get_real_address (msg);
	} else {
		realpt = (char*)hmsg;
	}
	if (to && !bsdsock_read_address(ctx, sb, to, tolen, &sb->host->peer)) {
		return;
	}

	sb->host->s = s;
	sb->host->buf    = realpt;
	sb->host->len    = len;
	sb->host->flags  = flags;
	sb->host->has_peer = to != 0;
	sb->host->action = 2;

	uae_sem_post (&sb->host->sem);

	WAITSIGNAL;

	// Implicitly re-enable REP_WRITE
	socket_reenable_events(sb, sd, REP_WRITE);
}

void host_recvfrom(TrapContext *ctx, SB, uae_u32 sd, uae_u32 msg, uae_u8 *hmsg, uae_u32 len, uae_u32 flags, uae_u32 addr, uae_u32 addrlen)
{
	int s;
	uae_char *realpt;
	uae_u32 capacity;

	sb->resultval = -1;
	s = getsock(ctx, sb, sd + 1);
	if (s == -1) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return;
	}
	if (hmsg == NULL) {
		if (!addr_valid (_T("host_recvfrom1"), msg, 4)) {
			bsdsocklib_seterrno (ctx, sb, 14); /* EFAULT */
			return;
		}
		realpt = (char*)get_real_address (msg);
	} else {
		realpt = (char*)hmsg;
	}
	if (!bsdsock_address_buffer(ctx, sb, addr, addrlen, &capacity)) {
		return;
	}

	sb->host->s      = s;
	sb->host->buf    = realpt;
	sb->host->len    = len;
	sb->host->flags  = flags;
	sb->host->want_peer = addr != 0;
	sb->host->has_peer = false;
	sb->host->action = 3;

	uae_sem_post (&sb->host->sem);

	WAITSIGNAL;

	if ((int)sb->resultval >= 0) {
		peer_to_guest(ctx, sb, addr, addrlen, capacity);
	}

	// Implicitly re-enable REP_READ and REP_OOB
	socket_reenable_events(sb, sd, REP_READ | REP_OOB);
}

uae_u32 host_shutdown(TrapContext *ctx, SB, uae_u32 sd, uae_u32 how)
{
	SOCKET s;

	write_log("shutdown(%d,%d) -> ", sd, how);
	s = getsock(ctx, sb, sd + 1);

	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		write_log("failed (%d)\n", sb->sb_errno);
		return -1;
	}
	if (shutdown (s, how)) {
		SETERRNO;
		write_log("failed (%d)\n", sb->sb_errno);
		return -1;
	}
	write_log("OK\n");
	return 0;
}

int host_socket_events(TrapContext *ctx, SB, int sd, SOCKET_TYPE s, int events)
{
	if (events)
		register_socket_events(sb, sd, s, events);
	else
		unregister_socket_events(sb, sd);
	return 0;
}

int host_socket_error(SOCKET_TYPE s)
{
	int error = 0;
	socklen_t length = sizeof(error);
	if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&error, &length) < 0)
		return mapErrno(errno);
	return mapErrno(error);
}

int host_socket_option(TrapContext *ctx, SB, SOCKET_TYPE s,
	uae_u32 level, uae_u32 name, bsdsock_option *option, bool get)
{
#ifdef __APPLE__
	if (get && level == 0xffff && name == 0x1008) { /* SO_TYPE */
		std::lock_guard<std::mutex> guard(socket_metadata_mutex);
		if (icmp_datagram_sockets.count(s)) {
			option->value[0] = SOCK_RAW;
			return 0;
		}
	}
#endif
	if (get && level == 0xffff && name == 2) {
		option->value[0] = is_listener(s);
		return 0;
	}
	if (get && level == 0xffff && name == 0x1007) {
		option->value[0] = bsdsock_get_socket_error(s);
		return 0;
	}
	int nativelevel = mapsockoptlevel(level);
	int nativeopt = mapsockoptname(nativelevel, name);
	if (nativeopt < 0) {
		bsdsocklib_seterrno(ctx, sb, 42); /* ENOPROTOOPT */
		return -1;
	}
	int value = option->value[0];
	unsigned char byte = value;
	struct linger linger = { (int)option->value[0], (int)option->value[1] };
	struct timeval timeout = { (time_t)option->value[0], (suseconds_t)option->value[1] };
	void *data = &value;
	socklen_t length = sizeof(value);
	switch (option->kind) {
	case BSDOPT_BYTE: data = &byte; length = sizeof(byte); break;
	case BSDOPT_BYTES: data = option->bytes; length = option->length; break;
	case BSDOPT_LINGER: data = &linger; length = sizeof(linger); break;
	case BSDOPT_TIMEVAL: data = &timeout; length = sizeof(timeout); break;
	default: break;
	}
	int result = get ? getsockopt(s, nativelevel, nativeopt, data, &length) :
		setsockopt(s, nativelevel, nativeopt, data, length);
	if (result < 0) {
		SETERRNO;
		return -1;
	}
	if (get) {
		switch (option->kind) {
		case BSDOPT_BYTE: option->value[0] = byte; break;
		case BSDOPT_BYTES: option->length = length; break;
		case BSDOPT_LINGER:
			option->value[0] = linger.l_onoff;
			option->value[1] = linger.l_linger;
			break;
		case BSDOPT_TIMEVAL:
			option->value[0] = timeout.tv_sec;
			option->value[1] = timeout.tv_usec;
			break;
		default:
			option->value[0] = nativelevel == SOL_SOCKET && nativeopt == SO_ERROR ?
				mapErrno(value) : value;
			break;
		}
	}
	return 0;
}

int host_socket_blocking(TrapContext *ctx, SB, SOCKET_TYPE s, bool blocking)
{
	int flags = fcntl(s, F_GETFL);
	if (flags < 0 || fcntl(s, F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK) < 0) {
		SETERRNO;
		return -1;
	}
	return 0;
}

uae_u32 host_socket_ioctl(TrapContext *ctx, SB, uae_u32 sd, uae_u32 request, uae_u32 arg)
{
	sd++;
	int sock = getsock(ctx, sb, sd);
	int r;

	if (sock == INVALID_SOCKET) {
		sb->resultval = -1;
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return -1;
	}

	switch (request) {
	case 0x4004667F: /* FIONREAD */
	{
		int nbytes = 0;
		r = ioctl(sock, FIONREAD, &nbytes);

		if (r >= 0) {
			put_long (arg, nbytes);
			return 0;
		}
		break;
	}

	case 0x80106921: /* SIOCGIFADDR */
	case 0x80106923: /* SIOCGIFDSTADDR */
	case 0x80106925: /* SIOCGIFBRDADDR */
	case 0x80106927: /* SIOCGIFNETMASK */
	case 0xc0206911: /* SIOCGIFFLAGS */
	{
		struct ifreq ifr;
		memset(&ifr, 0, sizeof(ifr));
		// Read interface name from Amiga memory
		for (int i = 0; i < IFNAMSIZ - 1; i++) {
			ifr.ifr_name[i] = trap_get_byte(ctx, arg + i);
			if (ifr.ifr_name[i] == 0) break;
		}
		ifr.ifr_name[IFNAMSIZ - 1] = 0;
		r = ioctl(sock, request, &ifr);
		if (r >= 0) {
			// Write result back
			if (request == 0xc0206911) { // SIOCGIFFLAGS
				trap_put_word(ctx, arg + IFNAMSIZ, ifr.ifr_flags);
			} else { // Address IOCTLs
				copysockaddr_n2a(ctx, sb, arg + IFNAMSIZ, (struct sockaddr_in*)&ifr.ifr_addr, 16);
			}
		}
		return r;
	}

	case 0xc0086924: /* SIOCGIFCONF */
	{
		struct ifconf ifc;
		char buf[1024];
		ifc.ifc_len = sizeof(buf);
		ifc.ifc_buf = buf;
		r = ioctl(sock, SIOCGIFCONF, &ifc);
		if (r >= 0) {
			// Write back the interface list
			trap_put_long(ctx, arg, ifc.ifc_len);
			uae_u32 bufptr = trap_get_long(ctx, arg + 4);
			if (bufptr) {
				for (int i = 0; i < ifc.ifc_len && i < (int)sizeof(buf);) {
					struct ifreq *ifr = (struct ifreq*)(buf + i);
					// Write interface name
					for (int j = 0; j < IFNAMSIZ; j++) {
						trap_put_byte(ctx, bufptr + i + j, ifr->ifr_name[j]);
					}
					// Write address
					copysockaddr_n2a(ctx, sb, bufptr + i + IFNAMSIZ, (struct sockaddr_in*)&ifr->ifr_addr, 16);
					i += sizeof(struct ifreq);
				}
			}
		}
		return r;
	}

	} /* end switch */

	bsdsocklib_seterrno (ctx, sb, EINVAL);
	return -1;
}

int host_CloseSocket(TrapContext *ctx, SB, int sd)
{
	int s = getsock(ctx, sb, sd + 1);
	int retval;

	if (s == INVALID_SOCKET) {
		bsdsocklib_seterrno (ctx, sb, 9); /* EBADF */
		return -1;
	}

	write_log("CloseSocket Amiga: %d, NativeSide %d\n", sd, s);

	// Unregister from event monitoring if registered
	unregister_socket_events(sb, sd);
	// Clear pending event flags to prevent stale GetSocketEvents on fd reuse
	sb->ftable[sd] &= ~SET_ALL;
	if (checksd(ctx, sb, sd + 1))
		return 0;

	bsdsock_forget_socket_error(s);
	forget_socket_metadata(s);
	retval = close_socket (s);
	/* The host's errno is stale unless close() failed. */
	if (retval < 0) {
		SETERRNO;
	} else {
		bsdsocklib_seterrno (ctx, sb, 0);
	}
	releasesock (ctx, sb, sd + 1);
	return retval;
}

bsdsock_wait *host_wait_create()
{
	int descriptors[2];
	if (pipe(descriptors) < 0)
		return NULL;
	if (fcntl(descriptors[0], F_SETFL, O_NONBLOCK) < 0 ||
		fcntl(descriptors[1], F_SETFL, O_NONBLOCK) < 0) {
		close(descriptors[0]);
		close(descriptors[1]);
		return NULL;
	}
	bsdsock_wait *wait = new bsdsock_wait;
	wait->reader = descriptors[0];
	wait->writer = descriptors[1];
	return wait;
}

void host_wait_destroy(bsdsock_wait *wait)
{
	close(wait->reader);
	close(wait->writer);
	delete wait;
}

void host_wait_cancel(bsdsock_wait *wait)
{
	char byte = 1;
	while (write(wait->writer, &byte, 1) < 0 && errno == EINTR) {}
}

int host_wait_poll(bsdsock_wait *wait, bsdsock_pollfd *fds,
	unsigned int count, int milliseconds, int *error)
{
#ifdef __APPLE__
	/* Darwin poll() misses TCP urgent data. Use its unbounded select ABI
	 * with dynamically sized native bitmaps, rather than FD_SET macros. */
	int highest = wait->reader;
	for (unsigned int i = 0; i < count; i++)
		highest = std::max(highest, fds[i].socket);
	std::vector<uae_u32> sets[3];
	for (int set = 0; set < 3; set++)
		sets[set].resize((highest + 32) / 32);
	sets[0][wait->reader / 32] |= 1U << (wait->reader % 32);
	for (unsigned int i = 0; i < count; i++) {
		fds[i].ready = 0;
		for (int set = 0; set < 3; set++)
			if (fds[i].events & (1U << set))
				sets[set][fds[i].socket / 32] |= 1U << (fds[i].socket % 32);
	}
	timeval timeout = { milliseconds / 1000, (milliseconds % 1000) * 1000 };
	int result = select(highest + 1, (fd_set*)sets[0].data(),
		(fd_set*)sets[1].data(), (fd_set*)sets[2].data(),
		milliseconds < 0 ? NULL : &timeout);
	if (result < 0) {
		*error = mapErrno(errno);
		return *error == 4 ? -3 : -1;
	}
	if (sets[0][wait->reader / 32] & (1U << (wait->reader % 32)))
		return -2;
	for (unsigned int i = 0; i < count; i++)
		for (int set = 0; set < 3; set++)
			if (sets[set][fds[i].socket / 32] & (1U << (fds[i].socket % 32)))
				fds[i].ready |= 1U << set;
	return result;
#else
	std::vector<struct pollfd> native(count + 1);
	native[0].fd = wait->reader;
	native[0].events = POLLIN;
	for (unsigned int i = 0; i < count; i++) {
		fds[i].ready = 0;
		native[i + 1].fd = fds[i].socket;
		if (fds[i].events & BSDPOLL_READ) native[i + 1].events |= POLLIN;
		if (fds[i].events & BSDPOLL_WRITE) native[i + 1].events |= POLLOUT;
		if (fds[i].events & BSDPOLL_EXCEPT) native[i + 1].events |= POLLPRI | POLLRDBAND;
	}
	bsdsock_deadline deadline(milliseconds < 0 ? -1 : (uae_s64)milliseconds * 1000);
	for (;;) {
		int result = poll(native.data(), (unsigned int)native.size(), deadline.remaining_ms());
		if (result < 0) {
			*error = mapErrno(errno);
			return *error == 4 ? -3 : -1;
		}
		if (native[0].revents)
			return -2;
		int ready = 0;
		for (unsigned int i = 0; i < count; i++) {
			int events = native[i + 1].revents;
			if (events & POLLNVAL) {
				*error = 9;
				return -1;
			}
			fds[i].ready = 0;
			if (events & (POLLIN | POLLHUP | POLLERR)) fds[i].ready |= BSDPOLL_READ;
			if (events & (POLLOUT | POLLHUP | POLLERR)) fds[i].ready |= BSDPOLL_WRITE;
			if (events & (POLLPRI | POLLRDBAND)) fds[i].ready |= BSDPOLL_EXCEPT;
			fds[i].ready &= fds[i].events;
			if (fds[i].ready)
				ready++;
			else if (events & (POLLHUP | POLLERR))
				/* A hangup is not urgent data. Keep waiting on the other
				 * sockets and cancellation pipe without spinning on it. */
				native[i + 1].fd = -1;
		}
		if (ready || result == 0)
			return ready;
	}
#endif
}

uae_u32 host_inet_addr(const char *text)
{
	// Keep the native parser's legacy address syntax and return the numeric
	// value expected by the big-endian Amiga, independent of host byte order.
	return htonl(inet_addr(text));
}

uae_u32 host_gethostname(TrapContext *ctx, uae_u32 name, uae_u32 namelen)
{
	uae_char buf[256];
	size_t len;

	if (!trap_valid_address(ctx, name, namelen)) {
		return -1;
	}
	if (gethostname(buf, sizeof buf) < 0) {
		return -1;
	}
	buf[sizeof buf - 1] = 0;
	len = strlen(buf) + 1;
	if (len > namelen) {
		len = namelen;
	}
	trap_put_bytes(ctx, buf, name, (int)len);
	return 0;
}

// --- Wrap getservbyname, getservbyport, getprotobyname, getprotobynumber with mutex ---

FILE *host_networks_file()
{
	return fopen("/etc/networks", "r");
}

void host_getprotobyname (TrapContext *ctx, SB, uae_u32 name)
{
#if defined(__linux__)
	struct protoent *p = getprotobyname ((char *)get_real_address (name));
#else
	// Thread safety: protect non-reentrant getprotobyname
	std::lock_guard<std::mutex> lock(bsdsock_mutex);
	struct protoent *p = getprotobyname ((char *)get_real_address (name));
#endif
	write_log("Getprotobyname(%s) = %p\n", get_real_address (name), p);
	if (p == NULL) {
		SETHERRNO;
		SETERRNO;
		return;
	}
	copyProtoent(ctx, sb, p);
}

void host_getprotobynumber(TrapContext *ctx, SB, uae_u32 number)
{
#if defined(__linux__)
	struct protoent *p = getprotobynumber(number);
#else
	// Thread safety: protect non-reentrant getprotobynumber
	std::lock_guard<std::mutex> lock(bsdsock_mutex);
	struct protoent *p = getprotobynumber(number);
#endif
	write_log("getprotobynumber(%d) = %p\n", number, p);
	if (p == NULL) {
		SETHERRNO;
		SETERRNO;
		return;
	}
	copyProtoent(ctx, sb, p);
}

void host_getservbynameport(TrapContext *ctx, SB, uae_u32 nameport, uae_u32 proto, uae_u32 type)
{
	struct servent *s;
#if defined(__linux__)
	s = (type) ?
		getservbyport (htons((unsigned short)nameport), (char *)get_real_address (proto)) :
		getservbyname ((char *)get_real_address (nameport), (char *)get_real_address (proto));
#else
	// Thread safety: protect non-reentrant getservby* functions
	std::lock_guard<std::mutex> lock(bsdsock_mutex);
	s = (type) ?
		getservbyport (htons((unsigned short)nameport), (char *)get_real_address (proto)) :
		getservbyname ((char *)get_real_address (nameport), (char *)get_real_address (proto));
#endif
	if (type) {
		write_log("Getservbyport(%d, %s) = %p\n", nameport, get_real_address (proto), s);
	} else {
		write_log("Getservbyname(%s, %s) = %p\n", get_real_address (nameport), get_real_address (proto), s);
	}
	if (s != NULL) {
		bsdsock_copy_servent(ctx, sb, s->s_name, s->s_aliases,
			(unsigned short)ntohs(s->s_port), s->s_proto);
	} else {
		// Free previous allocation and clear so Amiga side returns NULL
		if (sb->servent) {
			uae_FreeMem(ctx, sb->servent, sb->serventsize, sb->sysbase);
		}
		sb->servent = 0;
		SETHERRNO;
		SETERRNO;
		return;
	}
}

void host_gethostbynameaddr (TrapContext *ctx, SB, uae_u32 name, uae_u32 namelen, long addrtype)
{
	sb->host->name      = name;
	sb->host->a_addrlen = namelen;
	sb->host->flags     = addrtype;
	if (addrtype == -1)
		sb->host->action  = 4;
	else
		sb->host->action = 7;

	drop_hostent(sb);
	uae_sem_post (&sb->host->sem);

	WAITSIGNAL;

	unix_hostent_copy hostent;
	if (sb->eintr) {
		take_hostent(sb, &hostent);
		bsdsocklib_seterrno(ctx, sb, 4); /* EINTR */
		bsdsocklib_setherrno(ctx, sb, 2); /* TRY_AGAIN */
	} else {
		bsdsocklib_setherrno(ctx, sb, sb->host->herror);
		if (take_hostent(sb, &hostent)) {
			copyHostent(ctx, &hostent, sb);
		}
	}
}
