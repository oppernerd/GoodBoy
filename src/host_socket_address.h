#pragma once
// Include after the platform socket headers.
#include "host_lookup.h"
#include <cstring>

struct host_socket_address
{
	sockaddr_storage storage{};
	int length = 0, family = AF_INET;
	host_socket_address(const host_lookup::address& addr, uint16_t port)
	{
		if (addr.ipv6)
		{
			family = AF_INET6;
			sockaddr_in6 value{};
			value.sin6_family = AF_INET6; value.sin6_port = htons(port);
			std::memcpy(&value.sin6_addr, addr.bytes.data(), 16);
			std::memcpy(&storage, &value, sizeof(value));
			length = sizeof(value);
		}
		else
		{
			sockaddr_in value{};
			value.sin_family = AF_INET; value.sin_port = htons(port);
			std::memcpy(&value.sin_addr, addr.bytes.data(), 4);
			std::memcpy(&storage, &value, sizeof(value));
			length = sizeof(value);
		}
	}
	const sockaddr* data() const { return reinterpret_cast<const sockaddr*>(&storage); }
};
