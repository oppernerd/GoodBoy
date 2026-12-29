#include "save_state.h"
#include "cartridge_infrared.h"
#include "cgb_clock.h"

namespace
{
	struct optical_port
	{
		bool attached = false;
		bool selected = false;
		bool input = false;
		bool led = false;
		const uint32_t* frame_clock = nullptr;
		uint64_t frame_base = 0;
	} port;

	cartridge_ir_output_callback output_callback = nullptr;
	void (*sync_callback)() = nullptr;

	uint64_t master_time()
	{
		if (hardware_is_cgb()) return cgb_clock.master_ticks;
		return 2 * (port.frame_base + (port.frame_clock ? *port.frame_clock : 0));
	}

	void change_led(bool light)
	{
		if (port.led == light) return;
		port.led = light;
		if (output_callback) output_callback(light, master_time());
	}
}

uint64_t cartridge_clock_master_ticks() { return master_time(); }

void cartridge_ir_attach()
{
	cartridge_ir_detach();
	port.attached = true;
}

void cartridge_ir_detach()
{
	change_led(false);
	port = {};
}

bool cartridge_ir_attached() { return port.attached; }

void cartridge_ir_bind_frame_clock(const uint32_t& frame_clock)
{
	if (!port.attached || hardware_is_cgb()) return;
	port.frame_clock = &frame_clock;
	port.frame_base = 0;
}

void cartridge_ir_frame_boundary(uint32_t frame_clocks)
{
	if (port.frame_clock) port.frame_base += frame_clocks;
}

void cartridge_ir_select(bool selected)
{
	if (!port.attached) return;
	if (sync_callback && port.selected != selected) sync_callback();
	port.selected = selected;
	// Nominal cartridge behavior: exiting the optical window turns the
	// transmitter off. Do not feed the LED back into its own detector.
	if (!selected) change_led(false);
}

void cartridge_ir_set_input(bool light)
{
	if (port.attached) port.input = light;
}

bool cartridge_ir_input()
{
	if (port.attached && port.selected && sync_callback) sync_callback();
	return port.attached && port.selected && port.input;
}

void cartridge_ir_write_led(bool light)
{
	if (port.attached && port.selected)
	{
		if (sync_callback) sync_callback();
		change_led(light);
	}
}

bool cartridge_ir_led() { return port.led; }

void cartridge_ir_set_output_callback(cartridge_ir_output_callback callback)
{
	output_callback = callback;
}



void cartridge_ir_set_sync_callback(void (*callback)())
{
	sync_callback = callback;
}

void cartridge_ir_state(state_archive& ar)
{
	ar(port.attached, port.selected, port.input, port.led, port.frame_base);
}
