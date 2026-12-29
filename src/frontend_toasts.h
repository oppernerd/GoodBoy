#pragma once

#include "frontend_session.h"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// UI-thread, wall-clock notifications. Neither the worker nor the LCD
// presentation/capture path owns or draws these.
enum class toast_kind { screenshot, pause, slot, command, speed, audio, display, link };

class frontend_toasts
{
public:
	struct toast
	{
		toast_kind kind;
		std::string title, detail, tooltip;
		uint64_t until;
		bool overlay;
	};

	bool enabled() const { return enabled_; }

	void set_enabled(bool enabled)
	{
		if (enabled_ == enabled) return;
		enabled_ = enabled;
		if (!enabled_)
		{
			// Hide existing overlays immediately. Retain the brief
			// status-bar confirmations (including the filename tooltip),
			// but never replay these as overlays when re-enabled.
			std::erase_if(items_, [](const toast& t) { return !has_status_notice(t.kind); });
			for (auto& t : items_) t.overlay = false;
		}
	}

	bool has_visible_items() const
	{
		return enabled_ && std::any_of(items_.begin(), items_.end(), [](const toast& t) { return t.overlay; });
	}

	void expire(uint64_t now)
	{
		std::erase_if(items_, [now](const toast& t) { return now >= t.until; });
	}

	void remove(toast_kind kind)
	{
		std::erase_if(items_, [kind](const toast& t) { return t.kind == kind; });
	}

	void post(uint64_t now, toast_kind kind, std::string title, std::string detail = {},
		std::string tooltip = {})
	{
		expire(now);
		// New slot selections, volume changes and repeated commands
		// replace their own toast rather than flooding the screen.
		remove(kind);
		if (!enabled_ && !has_status_notice(kind)) return;
		if (items_.size() >= 4)
		{
			// A screenshot must retain its filename even if other
			// hotkeys are used immediately after the capture completes.
			const auto old = std::find_if(items_.rbegin(), items_.rend(),
				[](const toast& t) { return t.kind != toast_kind::screenshot; });
			items_.erase(std::prev(old.base()));
		}
		items_.insert(items_.begin(), {kind, std::move(title), std::move(detail),
			std::move(tooltip), now + (kind == toast_kind::screenshot ? 5000u : 2200u), enabled_});
	}

	const std::vector<toast>& items() const { return items_; }

	const toast* status_notice() const
	{
		// Keep the familiar filename tooltip on the status bar; the
		// other actions already have a persistent status indicator.
		for (const auto& t : items_) if (t.kind == toast_kind::screenshot) return &t;
		for (const auto& t : items_) if (t.kind == toast_kind::command) return &t;
		return nullptr;
	}

private:
	static bool has_status_notice(toast_kind kind)
	{
		return kind == toast_kind::screenshot || kind == toast_kind::command;
	}
	bool enabled_ = true;
	std::vector<toast> items_;
};

// Compare acknowledged snapshots, never submitted requests. In particular
// a remote pause can keep the guest paused after a local resume, and a
// rejected command must not produce a success notification.
class frontend_toast_observer
{
	frontend_status previous_;
	bool initialized_ = false;
public:
	void update(const frontend_status& status, frontend_toasts& toasts, uint64_t now)
	{
		if (status.busy) return;
		const bool same_rom = initialized_ && previous_.loaded && status.loaded &&
			previous_.generation == status.generation;
		if (initialized_ && previous_.generation != status.generation)
		{
			for (auto kind : {toast_kind::pause, toast_kind::slot, toast_kind::command, toast_kind::speed})
				toasts.remove(kind);
		}
		if (same_rom)
		{
			// Preferences already explains its automatic pause; do not
			// overlay the dialog or claim a resume when the peer is paused.
			if (!previous_.preferences_open && !status.preferences_open)
			{
				if (status.paused != previous_.paused)
				{
					toasts.remove(toast_kind::speed);
					toasts.post(now, toast_kind::pause, status.paused ?
						(status.link.peer_paused && !status.manual_paused ? "Paused by link peer" : "Paused") : "Resumed");
				}
				else if (status.rewinding != previous_.rewinding)
					toasts.post(now, toast_kind::speed, status.rewinding ?
						"Rewinding " + std::to_string(status.rewind_speed) + "x" : "Rewind stopped");
				else if (!status.paused && status.fast_forward_speed != previous_.fast_forward_speed)
					toasts.post(now, toast_kind::speed, status.fast_forward_speed > 1 ?
						"Fast-forward " + std::to_string(status.fast_forward_speed) + "x" : "Normal speed");
			}
			else if (status.preferences_open) toasts.remove(toast_kind::speed);
		}
		if (status.notice_serial != previous_.notice_serial && !status.notice.empty())
			toasts.post(now, toast_kind::command, status.notice);
		if (initialized_ && status.link.state != previous_.link.state)
		{
			if (status.link.state == link_bgb_state::connected)
				toasts.post(now, toast_kind::link, "Link connected");
			else if (status.link.state == link_bgb_state::disconnected)
				toasts.post(now, toast_kind::link, "Link offline");
			else if (status.link.state == link_bgb_state::listening)
				toasts.post(now, toast_kind::link, "Link listening");
		}
		previous_ = status;
		initialized_ = true;
	}
};
