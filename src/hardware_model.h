#pragma once
#include <stdint.h>
#include <string_view>

// Physical hardware selection is fixed for the lifetime of a loaded ROM.
// CGB compatibility (monochrome) mode is separate from the actual model.
enum class hardware_model : uint8_t { dmg, cgb };
enum class hardware_request : uint8_t { automatic, dmg, cgb };

inline hardware_model current_hardware_model = hardware_model::dmg;

inline constexpr bool cartridge_supports_cgb(uint8_t flag)
{
    return (flag & 0x80) != 0;
}
inline constexpr hardware_model resolve_hardware(hardware_request request, uint8_t flag)
{
    if (request == hardware_request::dmg) return hardware_model::dmg;
    if (request == hardware_request::cgb) return hardware_model::cgb;
    return cartridge_supports_cgb(flag) ? hardware_model::cgb : hardware_model::dmg;
}
inline constexpr bool parse_hardware_request(std::string_view value, hardware_request& result)
{
    if (value == "auto") result = hardware_request::automatic;
    else if (value == "dmg") result = hardware_request::dmg;
    else if (value == "cgb") result = hardware_request::cgb;
    else return false;
    return true;
}
inline bool hardware_is_cgb() { return current_hardware_model == hardware_model::cgb; }
