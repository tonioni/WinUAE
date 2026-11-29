#ifndef UAE_BSDSOCKET_NETDB_H
#define UAE_BSDSOCKET_NETDB_H

#include "uae/types.h"
#include <cstdio>
#include <string>
#include <vector>

struct bsdsock_netent {
	std::string name;
	std::vector<std::string> aliases;
	uae_u32 network;
};

/* A null name selects a host-order network number. Results own their data. */
FILE *host_networks_file();
bool host_getnetbynameaddr(const char *name, uae_u32 network,
	bsdsock_netent *result);
bool bsdsock_find_network(FILE *file, const char *name, uae_u32 network,
	bsdsock_netent *result);

#endif
