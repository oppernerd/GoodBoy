#pragma once

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>

enum class host_motion_mode { automatic, sensor, stick, off };

// Optional host-only stick assignment. Invalid axes select the default
// right-stick / single-left-stick policy; a configured pair is exact.
struct host_motion_axes
{
    SDL_GamepadAxis x = SDL_GAMEPAD_AXIS_INVALID;
    SDL_GamepadAxis y = SDL_GAMEPAD_AXIS_INVALID;
    bool invert_x = false;
    bool invert_y = false;
    bool configured() const { return x != SDL_GAMEPAD_AXIS_INVALID && y != SDL_GAMEPAD_AXIS_INVALID; }
};

struct host_motion_sample
{
    float x = 0, y = 0; // cartridge-axis units of g
    bool operator==(const host_motion_sample&) const = default;
};

// SDL acceleration is specific force, in m/s^2, including gravity.
// For a horizontal controller tilted downhill to the right/top, the
// in-plane component is left/bottom respectively. MBC7 counts decrease
// toward the right/bottom and increase toward the left/top.
inline bool host_motion_from_sensor(const float (&data)[3], host_motion_sample& sample)
{
    if (!std::isfinite(data[0]) || !std::isfinite(data[1]) || !std::isfinite(data[2]))
        return false;
    sample = {data[0] / SDL_STANDARD_GRAVITY, -data[1] / SDL_STANDARD_GRAVITY};
    return true;
}

inline float host_motion_axis(Sint16 value)
{
    return value < 0 ? float(value) / 32768.0f : float(value) / 32767.0f;
}

inline host_motion_sample host_motion_from_stick(Sint16 x, Sint16 y)
{
    constexpr float deadzone = 0.12f;
    const float dx = host_motion_axis(x), dy = host_motion_axis(y);
    const float length = std::hypot(dx, dy);
    if (length <= deadzone) return {};
    // Radial dead zone and a unit circle: simulated stationary tilt cannot
    // have an in-plane gravity component larger than one g.
    const float gain = ((std::min)(length, 1.0f) - deadzone) /
        ((1.0f - deadzone) * length);
    return {-dx * gain, -dy * gain};
}

// Only the presentation thread uses these handles and SDL calls. The
// guest receives a pair of sample values, not SDL events or handles.
struct host_motion_pad
{
    SDL_SensorType sensor = SDL_SENSOR_INVALID;
    SDL_GamepadAxis axis_x = SDL_GAMEPAD_AXIS_INVALID;
    SDL_GamepadAxis axis_y = SDL_GAMEPAD_AXIS_INVALID;
    bool invert_x = false, invert_y = false;

    void close(SDL_Gamepad* pad)
    {
        if (sensor != SDL_SENSOR_INVALID && SDL_GamepadConnected(pad))
            SDL_SetGamepadSensorEnabled(pad, sensor, false);
        sensor = SDL_SENSOR_INVALID;
        axis_x = axis_y = SDL_GAMEPAD_AXIS_INVALID;
        invert_x = invert_y = false;
    }

    void configure(SDL_Gamepad* pad, host_motion_mode mode, const host_motion_axes& axes = {})
    {
        close(pad);
        if (mode == host_motion_mode::off) return;
        if (mode != host_motion_mode::stick)
        {
            // Some split controllers expose only per-side sensors.
            for (auto type : {SDL_SENSOR_ACCEL, SDL_SENSOR_ACCEL_R, SDL_SENSOR_ACCEL_L})
            {
                if (SDL_GamepadHasSensor(pad, type) &&
                    SDL_SetGamepadSensorEnabled(pad, type, true))
                {
                    sensor = type;
                    break;
                }
            }
        }
        if (mode != host_motion_mode::sensor)
        {
            // An explicit pair is not silently replaced by the default
            // stick if this controller lacks either requested axis.
            if (axes.configured())
            {
                if (SDL_GamepadHasAxis(pad, axes.x) && SDL_GamepadHasAxis(pad, axes.y))
                {
                    axis_x = axes.x;
                    axis_y = axes.y;
                    invert_x = axes.invert_x;
                    invert_y = axes.invert_y;
                }
            }
            // Right stick is independent of the default joypad bindings.
            // Single-stick controllers may use their left stick instead.
            else if (SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) &&
                SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY))
            {
                axis_x = SDL_GAMEPAD_AXIS_RIGHTX;
                axis_y = SDL_GAMEPAD_AXIS_RIGHTY;
            }
            else if (SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) &&
                     SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFTY))
            {
                axis_x = SDL_GAMEPAD_AXIS_LEFTX;
                axis_y = SDL_GAMEPAD_AXIS_LEFTY;
            }
        }
    }

    bool read_sensor(SDL_Gamepad* pad, host_motion_sample& sample) const
    {
        if (sensor == SDL_SENSOR_INVALID || !SDL_GamepadConnected(pad)) return false;
        float data[3]{};
        return SDL_GetGamepadSensorData(pad, sensor, data, 3) &&
            host_motion_from_sensor(data, sample);
    }

    bool read_stick(SDL_Gamepad* pad, host_motion_sample& sample) const
    {
        if (axis_x == SDL_GAMEPAD_AXIS_INVALID || !SDL_GamepadConnected(pad)) return false;
        sample = host_motion_from_stick(SDL_GetGamepadAxis(pad, axis_x),
                                       SDL_GetGamepadAxis(pad, axis_y));
        if (invert_x) sample.x = -sample.x;
        if (invert_y) sample.y = -sample.y;
        return true;
    }
};
