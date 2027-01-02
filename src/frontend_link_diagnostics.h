#pragma once
#include "frontend_session.h"
#include "gfx.h"
#include <imgui.h>

// Only consumes the already published worker snapshot. Opening or closing
// this window does not send a command, release input or service a device.
class frontend_link_diagnostics
{
public:
	bool visible() const { return context_ || fallback_; }
	bool owns(SDL_WindowID id) const { return context_ && id && gfx_window_id(context_) == id; }

	void set_visible(bool show)
	{
		if (show == visible()) return;
		if (show)
		{
			context_ = gfx_init_viewer(650, 400, "GoodBoy - Link diagnostics", 1, 1);
			if (!gfx_is_imgui_viewer(context_))
			{
				if (context_) gfx_destroy(context_);
				context_ = nullptr;
				fallback_ = true;
			}
		}
		else
		{
			fallback_ = false;
			if (auto* context = context_)
			{
				context_ = nullptr;
				gfx_destroy(context);
			}
		}
	}

	void prepare_imgui(const frontend_status& status)
	{
		if (context_)
			gfx_set_imgui_viewer_draw(context_, [&status] { draw(status); });
		else if (fallback_)
		{
			ImGui::SetNextWindowSize(ImVec2(580, 390), ImGuiCond_FirstUseEver);
			if (ImGui::Begin("Link diagnostics", &fallback_, ImGuiWindowFlags_NoSavedSettings)) draw(status);
			ImGui::End();
		}
	}

private:
	static const char* yes(bool value) { return value ? "Yes" : "No"; }
	static const char* event(const char* value) { return *value ? value : "None"; }
	static void count(const char* label, uint64_t value)
	{
		ImGui::Text("%s: %llu", label, static_cast<unsigned long long>(value));
	}
	static void endpoint(const link_diagnostic_endpoint& ep)
	{
		if (ep.port)
			ImGui::TextWrapped("Requested %s: %s (port %u)", ep.listener ? "listener" : "peer", ep.host.data(), unsigned(ep.port));
		else ImGui::TextUnformatted("No endpoint selected");
	}
	static void bgb(const frontend_status& status)
	{
		const auto& d = status.link_diagnostics;
		ImGui::Text("Connection: %s", d.phase);
		endpoint(d.endpoint);
		ImGui::Text("Listener: %s    Reconnecting: %s", yes(status.link.listener), yes(status.link.reconnecting));
		ImGui::Text("Local: %s", !d.local_running ? "Stopped" : d.local_paused ? "Paused" : "Running");
		ImGui::Text("Peer: %s", !d.peer_status_seen ? "Status unknown" : status.link.peer_paused ? "Paused" : d.peer_running ? "Running" : "Stopped");
		ImGui::Text("Peer reconnect support: %s", yes(d.peer_reconnect));
		if (status.link.have_reply_latency)
			ImGui::Text("Last reply latency: %.2f ms (host elapsed)", status.link.reply_latency_ms);
		ImGui::TextWrapped("Last disconnect/error: %s", event(d.last_reason));
		if (*d.last_detail) ImGui::TextWrapped("Detail: %s", d.last_detail);
		ImGui::Separator();
		ImGui::TextUnformatted("Current or last TCP session");
		count("Packets sent", d.tx_packets);
		count("Packets received", d.rx_packets);
		count("Master requests", d.master_requests);
		count("Active replies", d.active_replies);
		count("Inactive replies", d.inactive_replies);
		count("Passive requests", d.passive_requests);
		count("Passive declines", d.passive_declines);
		count("Elapsed guest dots", d.dots);
	}
	static void infrared(const frontend_status& status)
	{
		const auto& d = status.ir_diagnostics;
		const char* phase = "Offline";
		switch (status.ir.state)
		{
		case link_ir_state::listening: phase = "Listening"; break;
		case link_ir_state::connecting: phase = d.resolving ? "Resolving hostname" : "Connecting"; break;
		case link_ir_state::handshaking: phase = "Negotiating"; break;
		case link_ir_state::connected: phase = "Connected"; break;
		default: break;
		}
		ImGui::Text("Connection: %s", phase);
		endpoint(d.endpoint);
		ImGui::Text("Available on selected model: %s", yes(status.ir_supported));
		ImGui::Text("Local paused: %s    Peer paused: %s", yes(d.local_paused), yes(status.ir.peer_paused));
		ImGui::Text("Transmit light: %s    Delivered receive light: %s", yes(d.tx_light), yes(d.delivered_rx_light));
		ImGui::TextWrapped("Last disconnect/error: %s", event(d.last_reason));
		ImGui::Separator();
		ImGui::TextUnformatted("Current or last infrared session");
		count("Sent progress (master periods)", d.sent_progress);
		count("Peer progress (master periods)", d.peer_progress);
		count("Edges sent", d.sent_edges);
		count("Edges received", d.received_edges);
		count("Edges delivered", d.delivered_edges);
	}
	static void printer(const frontend_status& status)
	{
		const auto& d = status.printer_diagnostics;
		ImGui::Text("Attachment: %s", !status.printer_connected ? "Offline" : !status.loaded ? "Waiting for cartridge" : "Connected");
		ImGui::Text("Phase: %s", status.printer_connected && status.loaded ? d.phase : "Inactive");
		ImGui::TextWrapped("Last attachment event: %s", event(status.printer_event));
		ImGui::TextWrapped("Last protocol error: %s", event(d.last_error));
		if (status.printer_connected && status.loaded)
		{
			const auto flags = status.printer_status;
			ImGui::Text("Status: $%02X%s%s%s%s%s", unsigned(flags),
				flags & 1 ? " Checksum error" : "", flags & 2 ? " Printing" : "",
				flags & 4 ? " Image full" : "", flags & 8 ? " Unprocessed" : "",
				flags & 16 ? " Packet error" : "");
		}
		ImGui::Separator();
		ImGui::TextUnformatted("Current or last printer session");
		count("Complete packets", d.packets);
		count("Checksum errors", d.checksum_errors);
		count("Packet errors", d.packet_errors);
		count("Packet timeouts", d.packet_timeouts);
		count("Buffered image bytes", d.buffered_bytes);
		count("Elapsed guest dots", d.dots);
		count("Completed sheets retained", status.printer_paper ? status.printer_paper->size() : 0);
	}
	static void mobile(const frontend_status& status)
	{
		const auto& d = status.mobile_diagnostics;
		const auto& m = status.mobile;
		ImGui::Text("Mode: %s", d.mode);
		ImGui::Text("Phase: %s", d.phase);
		ImGui::Text("Attached: %s    Session established: %s", yes(m.attached), yes(m.session));
		ImGui::Text("Dialed: %s    ISP online: %s", yes(m.dialed), yes(m.online));
		ImGui::Text("P2P enabled: %s    Listening: %s", yes(d.p2p_enabled), yes(m.listening));
		ImGui::Text("Peer call: %s", m.peer ? event(d.peer_direction) : "None");
		ImGui::Text("Open sockets: %u    Resolving: %s", m.sockets, yes(m.resolving));
		const char* failure = m.failure == gb_mobile_failure::dns ? "DNS" :
			m.failure == gb_mobile_failure::connection ? "Connection" :
			m.failure == gb_mobile_failure::transfer ? "Transfer" : "None";
		ImGui::Text("Current transport failure: %s", failure);
		ImGui::TextWrapped("Last session event: %s", event(d.last_session_event));
		ImGui::TextWrapped("Last socket event: %s", event(d.last_socket_event));
		ImGui::TextWrapped("Last protocol/transport error: %s", event(d.last_error));
		ImGui::Separator();
		count("Commands executed", d.commands);
		count("Rejected packets", d.rejected_requests);
		count("Protocol error replies", d.protocol_errors);
	}
	static void draw(const frontend_status& status)
	{
		if (!ImGui::BeginTabBar("##link-diagnostics")) return;
		if (ImGui::BeginTabItem("BGB")) { bgb(status); ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Infrared")) { infrared(status); ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Printer")) { printer(status); ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Mobile Adapter")) { mobile(status); ImGui::EndTabItem(); }
		ImGui::EndTabBar();
	}

	gfx_context* context_ = nullptr;
	bool fallback_ = false;
};
