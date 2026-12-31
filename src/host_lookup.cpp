#include "host_lookup.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#endif

namespace host_lookup
{
	struct job
	{
		addresses result;
		std::atomic<bool> done{false};
	};

	bool numeric(std::string_view host, address& out)
	{
		if (host.empty() || host.size() > 45 || host.find('\0') != host.npos) return false;
		// Avoid OS-specific acceptance of octal/shorthand IPv4.
		address next;
		if (host.find(':') == host.npos)
		{
			for (unsigned i = 0; i < 4; ++i)
			{
				const auto dot = host.find('.');
				if ((i < 3) != (dot != host.npos)) return false;
				const auto part = host.substr(0, dot);
				if (part.empty() || part.size() > 3 || (part.size() > 1 && part[0] == '0')) return false;
				unsigned value = 0;
				for (char c : part)
				{
					if (c < '0' || c > '9') return false;
					value = value * 10 + unsigned(c - '0');
				}
				if (value > 255) return false;
				next.bytes[i] = uint8_t(value);
				if (dot != host.npos) host.remove_prefix(dot + 1);
			}
		}
		else
		{
			// InetPton accepts numeric literals without starting Winsock.
			char text[46]{};
			std::memcpy(text, host.data(), host.size());
			in6_addr parsed{};
			if (inet_pton(AF_INET6, text, &parsed) != 1) return false;
			next.ipv6 = true;
			std::memcpy(next.bytes.data(), &parsed, 16);
		}
		out = next;
		return true;
	}

	bool valid_hostname(std::string_view host)
	{
		if (host.empty() || host.size() > 254) return false;
		if (host.back() == '.') host.remove_suffix(1);
		if (host.empty() || host.size() > 253 ||
			host.find_first_not_of("0123456789.") == host.npos) return false;
		for (;;)
		{
			const auto dot = host.find('.');
			const auto label = host.substr(0, dot);
			if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
			for (char c : label)
				if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
					(c >= '0' && c <= '9') || c == '-')) return false;
			if (dot == host.npos) return true;
			host.remove_prefix(dot + 1);
		}
	}

	bool valid_host(std::string_view host, bool ipv6)
	{
		address addr;
		if (numeric(host, addr)) return ipv6 || !addr.ipv6;
		return valid_hostname(host);
	}

	bool mobile_unicast(const address& addr)
	{
		return !addr.ipv6 && addr.bytes[0] != 0 && addr.bytes[0] < 224;
	}

	bool request::start(std::string_view host, bool ipv6)
	{
		cancel();
		address addr;
		if (numeric(host, addr))
		{
			if (!ipv6 && addr.ipv6) return false;
			immediate_.values[0] = addr;
			immediate_.count = 1;
			return true;
		}
		if (!valid_hostname(host)) return false;
		// Captured shared state remains valid even when a session is cancelled
		// or the process is exiting. The resolver never sees guest objects.
		static const auto budget = std::make_shared<std::atomic<unsigned>>(0);
		unsigned used = budget->load(std::memory_order_relaxed);
		do { if (used >= 4) return false; }
		while (!budget->compare_exchange_weak(used, used + 1, std::memory_order_relaxed));
		try
		{
			auto next = std::make_shared<job>();
			auto slots = budget;
			std::thread([next, slots, name = std::string(host), ipv6] {
#ifdef _WIN32
				WSADATA data{};
				const bool initialized = WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
				const bool initialized = true;
#endif
				if (initialized)
				{
					addrinfo hints{};
					hints.ai_family = ipv6 ? AF_UNSPEC : AF_INET;
					hints.ai_socktype = SOCK_STREAM;
					addrinfo* list = nullptr;
					if (getaddrinfo(name.c_str(), nullptr, &hints, &list) == 0)
					{
						// Prefer IPv4 for dual-stack names so existing LAN/REON
						// listeners remain reachable. Keep separate AAAA candidates.
						for (int family : {AF_INET, AF_INET6})
							for (const auto* p = list; p && next->result.count < next->result.values.size(); p = p->ai_next)
							{
								if (p->ai_family != family || !p->ai_addr) continue;
								address a;
								if (family == AF_INET && p->ai_addrlen >= sizeof(sockaddr_in))
									std::memcpy(a.bytes.data(), &reinterpret_cast<const sockaddr_in*>(p->ai_addr)->sin_addr, 4);
								else if (family == AF_INET6 && ipv6 && p->ai_addrlen >= sizeof(sockaddr_in6))
								{
									const auto* v6 = reinterpret_cast<const sockaddr_in6*>(p->ai_addr);
									if (v6->sin6_scope_id) continue; // no interface-scoped IPv6 support
									a.ipv6 = true;
									std::memcpy(a.bytes.data(), &v6->sin6_addr, 16);
								}
								else continue;
								auto& r = next->result;
								if (std::find(r.values.begin(), r.values.begin() + r.count, a) == r.values.begin() + r.count)
									r.values[r.count++] = a;
							}
					}
					if (list) freeaddrinfo(list);
#ifdef _WIN32
					WSACleanup();
#endif
				}
				slots->fetch_sub(1, std::memory_order_relaxed);
				next->done.store(true, std::memory_order_release);
			}).detach();
			job_ = std::move(next);
			return true;
		}
		catch (...) { budget->fetch_sub(1, std::memory_order_relaxed); return false; }
	}

	status request::poll(addresses& out) const
	{
		if (immediate_.count) { out = immediate_; return status::found; }
		if (!job_) return status::failed;
		if (!job_->done.load(std::memory_order_acquire)) return status::waiting;
		out = job_->result;
		return out.count ? status::found : status::failed;
	}
}
