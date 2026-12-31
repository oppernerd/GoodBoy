#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

// Host-only endpoints. The wire protocols continue to carry their original
// guest clocks and packet formats; Mobile Adapter uses IPv4 destinations.
namespace host_lookup
{
	struct address
	{
		std::array<uint8_t,16> bytes{};
		bool ipv6 = false;
		bool operator==(const address&) const = default;
	};
	bool numeric(std::string_view host, address& out);
	bool valid_hostname(std::string_view host);
	bool valid_host(std::string_view host, bool ipv6 = true);
	bool mobile_unicast(const address& addr);
	struct addresses
	{
		std::array<address,16> values{};
		unsigned count = 0;
	};
	enum class status { waiting, found, failed };
	struct job;
	// Never blocks on the OS resolver, including cancellation/destruction.
	// At most four outstanding OS calls process-wide, even when abandoned.
	class request
	{
	public:
		bool start(std::string_view host, bool ipv6);
		status poll(addresses& out) const;
		void cancel() { job_.reset(); immediate_ = {}; }
		bool active() const { return bool(job_) || immediate_.count; }
	private:
		std::shared_ptr<job> job_;
		addresses immediate_;
	};
}
