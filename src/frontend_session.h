#pragma once
#include "cart.h"
#include "link_bgb.h"
#include <condition_variable>
#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

// Host-only messages. No SDL/UI thread reads mutable guest or socket state.
enum class frontend_action { load, close, reset, pause, resume, listen, connect, disconnect, cancel_listen };
struct frontend_command
{
	frontend_action action;
	std::string value;
	hardware_request model = hardware_request::automatic;
	compatibility_request compatibility = compatibility_request::automatic;
};
struct frontend_status
{
	bool loaded = false, paused = false, busy = false, mbc7 = false;
	bool native_cgb = false, double_speed = false;
	hardware_model model = default_dmg_model;
	std::string path, error;
	link_bgb_info link;
	uint64_t generation = 0;
};

class frontend_session
{
public:
	~frontend_session();
	bool start(std::optional<prepared_cartridge> initial = {});
	bool submit(frontend_command command);
	frontend_status status();
	void notify_host_change();
	void stop();
private:
	void run(std::optional<prepared_cartridge> initial);
	void publish();
	void execute(frontend_command command);
	void launch(prepared_cartridge&& cartridge);
	void close();
	std::mutex mutex_;
	std::condition_variable changed_;
	std::optional<frontend_command> pending_;
	std::thread worker_;
	frontend_status snapshot_, guest_;
	bool startup_link_ = true;
	std::atomic<bool> cancel_link_wait_{false};
};
