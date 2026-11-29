/* Shared BSD network database semantics, independent of host libc quirks. */
#include "sysconfig.h"
#include "sysdeps.h"

#ifdef BSDSOCKET
#include "bsdsocket_netdb.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <sstream>

static bool network_number(const std::string &text, uae_u32 *network)
{
	const char *part = text.c_str();
	uae_u32 value = 0;
	for (int count = 0; count < 4; count++) {
		if (*part < '0' || *part > '9')
			return false;
		char *end;
		errno = 0;
		unsigned long byte = strtoul(part, &end, 0);
		if (errno || end == part || byte > 255)
			return false;
		value = (value << 8) | byte;
		if (!*end) {
			*network = value;
			return true;
		}
		if (*end != '.')
			return false;
		part = end + 1;
	}
	return false;
}

bool bsdsock_find_network(FILE *file, const char *name, uae_u32 network,
	bsdsock_netent *result)
{
	for (;;) {
		std::string line;
		int ch;
		while ((ch = fgetc(file)) != EOF && ch != '\n')
			line += (char)ch;
		if (line.empty() && ch == EOF)
			break;
		std::istringstream fields(line.substr(0, line.find('#')));
		bsdsock_netent entry;
		std::string number, alias;
		if (!(fields >> entry.name >> number) ||
			!network_number(number, &entry.network))
			continue;
		while (fields >> alias)
			entry.aliases.push_back(alias);
		if (name ? entry.name == name ||
			std::find(entry.aliases.begin(), entry.aliases.end(), name) != entry.aliases.end() :
			entry.network == network) {
			*result = std::move(entry);
			return true;
		}
	}
	return false;
}

bool host_getnetbynameaddr(const char *name, uae_u32 network,
	bsdsock_netent *result)
{
	FILE *file = host_networks_file();
	if (!file)
		return false;
	bool found = bsdsock_find_network(file, name, network, result);
	fclose(file);
	return found;
}
#endif
