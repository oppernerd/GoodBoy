#pragma once
#include <stdint.h>

// Deterministic optical receiver envelope in 8,388,608 Hz master periods.
// Only RP accesses and changes of incident light need to settle it:
// it has no IRQ, DMA request, or other autonomous digital output.
class cgb_infrared_receiver
{
	// One fixed-strength reflected/input light source. These are nominal
	// envelope timings, not transistor-level or optical measurements.
	// Nintendo's programming manual (2.6.3.3) specifies an approximately
	// 25 us double-speed transmit pulse (~210 master periods). The old
	// 240-period warmed threshold rejected it outright. Allow a polling
	// margin with a nominal 160-period rise; retain the cold threshold,
	// sustained-light fade and saturation limits of the existing model.
	static constexpr uint32_t rise = 160;
	static constexpr uint32_t detect = 20140;
	static constexpr uint32_t idle_charge = detect - rise;
	static constexpr uint32_t fade = detect + 31500;
	// Leave room above the detection range so continuous light fades.
	static constexpr uint32_t saturation = fade + 508;

	uint64_t cursor = 0;
	uint32_t charge = 0;
	bool external_light = false;

	static constexpr bool sensing(uint8_t rp) { return (rp & 0xC0) == 0xC0; }
	bool illuminated(uint8_t rp) const { return external_light || (rp & 1); }

public:
	template<class Archive> void state_fields(Archive& ar) { ar(cursor, charge, external_light); }
	void reset() { *this = {}; }

	void settle(uint64_t now, uint8_t rp)
	{
		const uint64_t elapsed = now - cursor;
		cursor = now;
		// Approach the current equilibrium by exactly the elapsed amount.
		// Clamping before conversion also handles arbitrarily long idle gaps.
		const uint32_t target = !sensing(rp) ? 0 :
			(illuminated(rp) ? saturation : idle_charge);
		if (charge < target)
		{
			const uint32_t delta = target - charge;
			charge += elapsed < delta ? uint32_t(elapsed) : delta;
		}
		else
		{
			const uint32_t delta = charge - target;
			charge -= elapsed < delta ? uint32_t(elapsed) : delta;
		}
	}

	void set_input(uint64_t now, uint8_t rp, bool light)
	{
		settle(now, rp);
		external_light = light;
	}

	uint8_t read(uint64_t now, uint8_t rp, bool revision_e)
	{
		settle(now, rp);
		const bool received = sensing(rp) && illuminated(rp) &&
			charge >= detect && charge <= fade;
		return uint8_t((rp & 0xC1) | (revision_e ? 0x2C : 0x3C) |
					   (received ? 0 : 2));
	}
};
