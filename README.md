# GoodBoy

GoodBoy is a Game Boy emulator written in C++ with an SDL3 desktop frontend.
This project is maintained by oppernerd as a fork of the original
[GoodBoy by TheDrudgerist](https://github.com/TheDrudgerist/GoodBoy).
It focuses on accurate emulation of the original monochrome Game Boy (DMG),
with the DMG-CPU B hardware revision as its reference for timing-sensitive
behavior.

The goal is to reproduce how the hardware works, not simply how it appears to
work from the perspective of a game. GoodBoy combines an explicit clock-phase
architecture, hardware behavior informed by DMG netlists, and optimizations
that preserve the underlying timing model. It is designed to be both a
practical emulator for playing games and a useful platform for researching
Game Boy hardware.

## Features

| Subsystem | Support |
| --- | --- |
| CPU | SM83 instruction set, interrupts, HALT and STOP behavior, instruction-level and intra-cycle bus timing |
| PPU | 160 × 144 monochrome display, background, window, sprites, pixel FIFO timing, variable mode lengths, STAT behavior and OAM corruption modeling |
| APU | Both pulse channels, wave channel, noise channel, frame sequencer, sweep, envelopes, length counters, wave RAM behavior, stereo mixing and filtering |
| Memory | DMG memory map, bank switching, VRAM and OAM access restrictions, bus behavior and OAM DMA |
| Cartridges | ROM-only, ROM + RAM, MBC1 (including MBC1M multicarts), MBC2, MBC3 and MBC5 |
| Persistence | Battery-backed cartridge RAM, MBC3 real-time clock with persistent RTC state |
| Rumble | MBC5 rumble cartridges, with output to compatible SDL gamepads |
| Timer | DIV/TIMA/TMA/TAC, divider-edge behavior, delayed timer reload and interrupt timing |
| Serial | Internal and external clock transfers, serial interrupts and networked link-cable emulation using the BGB link protocol |
| Audio output | 48 kHz stereo output, adaptive pitch-preserving playback and crossfaded catch-up recovery |
| Input | Keyboard, SDL-compatible gamepads, configurable bindings |
| Host timing | Frame-target pacing, configurable maximum recovery speed, peer-aware recovery and bounded link synchronization |

GoodBoy currently targets **DMG mode**, not native Game Boy Color hardware.
DMG-compatible dual-mode cartridges can be used in their monochrome mode;
CGB-only games and cartridge controllers outside the list above are not
supported targets. The ROM extension alone does not determine compatibility.

## Getting started

### Building with CMake

GoodBoy uses a single CMake build for Windows and Linux, also intended for
macOS. The hardware core is shared across platforms; SDL3 handles desktop
windows, native file selection, audio and gamepads. The repository contains
source code and documentation rather than prebuilt binaries, generated IDE
projects or a bundled SDL SDK.

Requirements:

- CMake 3.16 or later (3.21 or later for the Visual Studio 2022 generator).
- A C++20-capable toolchain (MSVC, GCC or Clang) and a C compiler for
  building SDL3 when necessary.
- The platform's usual development tools and libraries.
- Internet access for the first build if a compatible SDL3 is not installed.

**SDL3 is managed automatically.** CMake first looks for an installed SDL3
package compatible with version 3.2 or newer. If it cannot find one, it
downloads the official SDL3 3.4.0 release, verifies its pinned SHA-256
checksum, and builds SDL3 as part of the same project. Subsequent builds in
the same build directory reuse the downloaded source and build artifacts.
There is no need to download an SDK, copy headers or configure library
paths by hand.

#### Windows

Install Visual Studio 2022 (or its Build Tools) with the **Desktop
development with C++** workload, Windows SDK and CMake tools. From a
PowerShell in the repository root:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\GoodBoy.exe -help
.\build\Release\GoodBoy.exe
```

Visual Studio is a multi-configuration generator: choose Release at build
time using `--config Release`. Do not pass `-DCMAKE_BUILD_TYPE=Release`
when configuring Visual Studio (or Xcode or Ninja Multi-Config); CMake
will ignore it and may report that the variable was unused. Ordinary
Ninja and Unix Makefiles are single-configuration generators. GoodBoy
now defaults to Release when no build type is specified. To choose another
configuration explicitly, pass e.g. `-DCMAKE_BUILD_TYPE=Debug` at configure
time.

The last command opens the file chooser. If you prefer the Visual Studio
IDE, open the CMake-generated solution in `build/`. GoodBoy is the default
startup project, with `Source Files` and `Header Files` filters; automatically
built SDL3 targets are grouped in an `SDL3` solution folder. CMake's utility
projects handle build coordination and regeneration and can be left alone.

To build for 32-bit Windows,
use a separate build directory and replace `-A x64` with `-A Win32`.
CMake copies the linked SDL3 DLL beside GoodBoy when linking against
a shared SDL3 target; no separate runtime download is needed for this
build.

#### Linux

Install a C/C++ toolchain, CMake and your distribution's development
packages for the SDL desktop and audio backends. For example, on a
recent Debian or Ubuntu system, the basic build tools can be installed with:

```sh
sudo apt install build-essential cmake pkg-config
```

If SDL3 is built from source, ensure the desktop and audio development
libraries are available too (for example X11 or Wayland, ALSA or
PulseAudio, and the relevant OpenGL libraries). SDL's own Linux build documentation, included in its source release,
lists distribution-specific development dependencies. SDL's CMake
configuration reports which backends are enabled.
CMake does not install system packages automatically.

From the repository root:

```sh
cmake -S . -B build
cmake --build build --parallel
./build/GoodBoy -help
./build/GoodBoy
```

Single-configuration builds default to Release. Explicit build types,
including Debug and RelWithDebInfo, are respected.

The same single-configuration CMake commands can be used on macOS with
the Xcode command-line tools (Clang) and CMake. macOS is not yet a verified
build target. When using a multi-configuration generator instead, select
the Release configuration with `cmake --build build --config Release`
and look for the executable under `build/Release/`.

On Linux, file selection uses an SDL-supported desktop dialog backend
(for example Zenity or a desktop portal). A graphical session and the
appropriate backend must be available; otherwise use `-rom` to skip the
chooser. A working video and audio backend is still needed for normal
desktop gameplay.

#### Installing on Linux

After building, install GoodBoy to the default CMake prefix (`/usr/local`
by default on Linux):

```sh
sudo cmake --install build
GoodBoy -rom "/path/to/game.gb"
```

The executable is installed as `GoodBoy` (case-sensitive) in the prefix's
`bin` directory. Run it from any working directory where that directory is
on `PATH`. Launch `GoodBoy` without arguments to open the file chooser.
For installation without administrator privileges, use a per-user prefix:

```sh
cmake --install build --prefix "$HOME/.local"
"$HOME/.local/bin/GoodBoy" -help
```

If needed, add `$HOME/.local/bin` to your shell's `PATH`. You can also set
`-DCMAKE_INSTALL_PREFIX=...` when configuring CMake. For a multi-configuration
build, add `--config Release` to the install command.

When CMake built its own shared SDL3, installation includes the required
SDL3 runtime and license in the installation prefix. The library lives in
GoodBoy's private library directory, with a relative runtime search path;
it does not replace a distribution's SDL3 package or require access to the
build directory. If CMake found an already-installed SDL3, GoodBoy continues
to use that installation. A statically linked SDL3 requires no separate
runtime library.

Input binding files are read from your user configuration directory (see
[Controls](#controls)), so a system-wide install does not require elevated
permissions to customize controls. Battery saves and RTC files continue
to live alongside the ROM, not the installed executable.

#### Optional SDL3 configuration

The default build needs no SDL-specific arguments. If you have an existing
SDL3 installation in a nonstandard location, you can optionally point
CMake to its installation prefix by adding
`-DCMAKE_PREFIX_PATH=/path/to/SDL3` to your platform's configure command
above. Keep the appropriate generator and any explicit configuration arguments.

To explicitly use the pinned release rather than an installed copy, use
`-DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON` at configure time. Use a fresh build
directory when changing generators, compiler, architecture or SDL3 setup.

Native Linux builds have been verified with GCC and SDL3 3.2.10 and 3.4.0,
including both installed-package and automatic-download paths. Previous
native-library tests exercised offscreen rendering, audio and asynchronous
file selection using SDL's actual dialog backend with a controlled subprocess.
These checks do not replace testing a visible desktop file chooser or physical
audio device. The cleaned source tree was also built and installed using an
existing SDL3 installation. Windows CMake and macOS builds were not part of
these Linux verification runs.

### Running a game

Launch without arguments to select a ROM through the SDL3 file chooser,
or open a ROM directly from a terminal. For example, from the repository
root after the CMake Release build:

**Linux (single-configuration generator):**

```sh
./build/GoodBoy -rom "My games/Tetris.gb"
```

**Windows (Visual Studio CMake generator):**

```powershell
.\build\Release\GoodBoy.exe -rom "My games/Tetris.gb"
```

For the remaining examples, substitute the appropriate path to your built
executable for `./GoodBoy`. Close the emulator normally to persist
battery-backed cartridge data. Both startup paths load the ROM before
starting the emulation worker. The desktop application starts from an
initialized DMG post-boot state; a separate Nintendo boot ROM is not
required.

Use ROMs you are entitled to use. Games are not included with the emulator.

When applicable, GoodBoy stores battery-backed RAM in a `.sav` file and
MBC3 clock state in a `.rtc` file alongside the ROM, using the same base
filename. Use separate ROM directories for simultaneous emulator instances
if cartridges save persistent data, to avoid competing writes.

### Controls

| Game Boy input | Keyboard | Gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad or left analog stick |
| A | A | South face button |
| B | S | East face button |
| Start | Enter | Start |
| Select | Space | Back |

Keyboard and gamepad inputs can be combined. To customize them, create a
`goodboy.keys` or `goodboy.pad` text file in the configuration directory:

| Platform | Configuration directory |
| --- | --- |
| Linux | `$XDG_CONFIG_HOME/goodboy/`, or `~/.config/goodboy/` if unset or empty |
| Windows and other platforms | Beside the executable (portable layout) |

GoodBoy creates the Linux configuration directory automatically on startup.
An absolute `XDG_CONFIG_HOME` is respected; relative values are ignored.
These are standard desktop configuration paths, not GoodBoy-specific
command-line options. If upgrading from a previous portable Linux build,
copy your existing binding files into the new directory. Files beside the
executable are no longer read on Linux. Missing files use built-in defaults;
if the configuration directory is unavailable, GoodBoy still starts with
default controls. The files are read once before starting emulation.

The format is `Action = input name`. Unspecified actions retain their defaults.

For example, to change just the keyboard buttons:

```ini
# goodboy.keys
A = Z
B = X
```

Or to swap the controller buttons and reduce rumble strength:

```ini
# goodboy.pad
A = east
B = south
Rumble = 30
```

The supported action names are A, B, Start, Select, Up, Down, Left and Right.
Use SDL input names for the corresponding keys and controller controls.
Controller axes can use a `+` or `-` suffix (for example, `leftx+`).
Rumble strength is an integer from 0 to 100 (default 50; 0 disables it).
Invalid or conflicting configurations fall back to the default bindings.

## Architecture

### One hardware timeline, explicit clock phases

The DMG runs at 4,194,304 T-clocks per second. A complete LCD frame spans
70,224 T-clocks, giving a nominal refresh rate of approximately 59.73 Hz.

GoodBoy uses the T-clock as its fundamental guest time unit, but a T-clock
does not have to be an indivisible operation. The shared clock model
([src/clock_phase.h](src/clock_phase.h)) defines named observation points:

```text
before_tick
    -> after_timer
    -> after_ppu
    -> after_apu
    -> after_dma
    -> after_serial
    -> after_tick
```

These are ordered observation points within a common emulated T-clock, not
additional hardware clocks or a claim that the real chip's subsystems run
sequentially. CPU bus activity can be scheduled at specific clock positions
and observe peripheral state at the appropriate phase. That lets timing
relationships be expressed directly instead of approximating every memory
access or register write at the end of an instruction.

The model includes hardware-oriented primitives for retained signals,
transparent latches, pulses, ripple counters and bus behavior. These are
particularly useful where the order of observations matters: interrupt
edges, timer reloads, APU register writes, OAM access, DMA and pixel
generation.

Hardware-sensitive behavior is informed by the DMG-CPU B netlists and
dmg-sim investigations. The emulator remains a behavioral implementation,
not a transistor-level or full netlist simulator.

The scheduler's ability to distinguish ordinary clock boundaries from
timing-sensitive internal observations also makes it possible to optimize
the common case without changing the hardware model. See
[Performance](#performance) for details.

### Host pacing and audio

Guest hardware timing is separate from the speed at which the host delivers
frames. The frame pacer ([src/host_pacing.h](src/host_pacing.h)) maintains a
wall-clock target derived from the exact guest frame period, carrying
fractional nanoseconds forward rather than accumulating rounding error.

A late frame creates recoverable time debt. GoodBoy can temporarily run
above nominal speed to repay that debt, subject to the configured recovery
speed, available audio recovery budget, and any active link-peer constraint.
Ordinary emulation remains at the correct Game Boy clock rate; the recovery
limit is not a permanent turbo setting.

The APU generates its native emulated signal independently of this host
policy. The host playback layer uses waveform-similarity overlap/add
(WSOLA) to adapt stereo audio tempo to actual production speed while
preserving pitch as far as practical. Crossfading also helps smooth audio
recovery when buffered material has to be skipped or joined. Audio adaptation
is not specific to multiplayer; it also responds to an overloaded host.

The SDL frontend keeps emulation work separate from the main-thread
presentation loop. Host waits, presentation and audio delivery do not
advance guest clocks on their own.

### Serial links

GoodBoy implements the Game Boy serial hardware and a TCP transport
compatible with the BGB link protocol. Two GoodBoy instances can communicate
directly, or a GoodBoy instance can connect to BGB.

The transport distinguishes continuous peer-clock reports from
serial-event timestamps. Relative clock references (including timestamp
rollover handling and serial-synchronized reference acquisition) allow
peers to start at different guest clock origins. Network delivery does not
replace the emulated bit clock.

The same host frame pacer is used with and without a peer:

- A link transition establishes a new host pacing epoch, so clock debt from
  before the session or from a disconnected peer is not repaid in a
  different session.
- A qualified peer-clock stream limits additional catch-up when GoodBoy
  approaches its default **two-frame lead allowance**.
- A separate default **six-frame lead threshold** can stall GoodBoy at
  frame boundaries when it is ahead of the peer. This does not ordinarily constrain
  nominal-speed frame delivery.
- A bounded serial turnaround allowance permits required external-clock
  transfer progress when a peer is waiting for its reply.
- During mandatory serial reply waits, GoodBoy can continue publishing
  appropriate clock reports without inventing guest clock progress.
  Duplicate timestamps indicate liveness, not additional peer time.

Synchronization depends on valid, sufficiently recent peer reports.
The gate also has a no-progress watchdog; neither lead threshold is a
guarantee that two instances will remain within that exact distance under
all transport conditions. Real-time multiplayer performance depends on
both peers and the connection.

See the companion [BGB-protocol.md](BGB-protocol.md) for the detailed protocol
investigation, rollover behavior, synchronization policy and network tests.

## Performance

GoodBoy is designed to make detailed hardware emulation practical during
normal gameplay. The clock-phase architecture provides the resolution
needed for difficult timing cases, but does not require the full phased
execution path for every T-clock or every CPU instruction.

The aim is to optimize the **common case**, rather than designing the
entire emulator around the most expensive hardware interactions.

### How the optimizations work

- **Quiet intervals:** A subsystem can establish that particular signals
  or state transitions will remain settled over a bounded interval. It
  can then advance its timebase or retain already valid state without
  repeatedly evaluating the same logic. Quiet intervals are limited by
  the next relevant event and invalidated when their assumptions change.
- **Fast paths:** Ordinary execution uses direct, specialized paths
  instead of invoking the full event or phase machinery unnecessarily.
  When a CPU access requires an interior phase, only that T-clock needs
  to be split; the clocks on either side can still use the ordinary path.
- **Derived-state caches:** Frequently used results, such as cartridge
  memory mappings, can be cached and refreshed when their underlying state
  changes instead of recomputed at every access.

Quiet does not mean that the entire Game Boy is idle: individual
subsystems can have quiet inputs or settled control signals while other
parts of the machine are actively working. For example:

| Subsystem | Optimized common case | Timing that must be preserved |
| --- | --- | --- |
| CPU and scheduler | Advance ordinary clock windows in bulk; invoke the phased path only for interior observations. | Bus accesses, interrupt sampling and the order of peripheral events. |
| Timer | Advance the divider across a certified quiet interval. | Divider edges, TIMA changes, reloads and interrupt requests. |
| PPU | Retain settled LCD control state and use specialized fetcher/shifter paths; coalesce eligible non-drawing intervals. | OAM entry sampling, live pixel generation, palette sampling and LCD mode transitions. |
| APU | Retain stable control state and coalesce short spans between relevant local events. | Wave and noise transitions, divider-driven events and every raw audio sample boundary. |
| Memory bus | Reuse derived ROM and external RAM mappings. | Bank changes, RAM enables, RTC selection and hardware access restrictions. |
| DMA and serial | Avoid unnecessary per-clock dispatch when the respective paths are inactive or quiet. | DMA ownership and transfers, serial clock edges, and scheduled link events. |

The peripheral scheduler
([src/peripheral_clock.h](src/peripheral_clock.h)) coordinates these
optimizations between existing CPU observation points. Its fast paths are
conditional on the participating domains being safe to advance. If a
dependency or event prevents an optimized advance, execution falls back
to the appropriate detailed path. Clocks still count toward the guest
timeline even when repetitive work is omitted.

This is why the phase architecture and performance optimizations
complement each other: precise event boundaries make it possible to
identify where detailed work is required and where it is redundant.
There is no need to choose a separate, less accurate emulation mode for
ordinary games.

### Measured performance

As an example of the impact of these optimizations, a headless benchmark
of seven commercial DMG games compared GoodBoy revisions `3f935a6` and
`d207260` on 22 December 2026. All tests ran on one pinned CPU
(AMD EPYC 9V74, GCC 14.2, release optimization), with the production guest
scheduler, PPU and APU active, but without native GPU presentation or
audio-device overhead.

| Gameplay comparison | Paired throughput |
| --- | ---: |
| GoodBoy `d207260` vs. earlier `3f935a6` | 114% |
| GoodBoy `d207260` vs. SameBoy 1.0.2 | 97% |
| GoodBoy `d207260` vs. Gambatte (libretro core) | 70% |

These are geometric means across the seven games of the per-game median
paired ratios. The revision comparison used five rounds; the cross-core
comparisons used three. GoodBoy retained its 48 kHz stereo output;
Gambatte used its native 32,768 Hz output path. A separate rate-matched
experiment did not establish a reliable overall speed gain from reducing
GoodBoy's output rate.

The revision comparison also checked startup and gameplay traces:
14 of 14 compared signature sets matched, including guest clock counts,
CPU and memory state, framebuffer hashes, raw digital audio and submitted
PCM. This is evidence that the measured optimizations preserved behavior
in the tested workloads, not a proof of equivalence for every possible
hardware state.

These results describe the specified earlier revisions and test
environment, not a fresh benchmark of the current desktop executable.
The comparators have different audio and hardware models, and shared-host
variability affects the measured ratios; the figures do not isolate the
cost of the phase architecture alone.

For performance testing, use Release builds, disable debug rendering
and tracing, and measure representative gameplay rather than relying
only on synthetic test ROMs or narrowly chosen worst-case workloads.
Compare guest state and output as well as throughput when changing
optimization paths.

## Linking two emulators

Link parameters are command-line switches, collected before starting the
emulation worker. The examples below use a POSIX-style executable path;
on Windows use `.\GoodBoy.exe`. Choose any free TCP port in place of 8765.

### GoodBoy to GoodBoy on the same computer

Open two separate terminals in the directory containing GoodBoy.

**Terminal 1 — listener:**

```sh
./GoodBoy -rom "Tetris.gb" -bgb-listen 127.0.0.1:8765
```

Wait for the console to report that it is listening.
The listener can continue emulating while waiting for an incoming connection;
there is no accept timeout.

**Terminal 2 — connecting peer:**

```sh
./GoodBoy -rom "Tetris.gb" -bgb-connect 127.0.0.1:8765
```

The client should connect to the already-running listener. Wait for the link handshake to finish
before initiating multiplayer. A failed startup connection is not a
request to wait indefinitely for a server to appear: start the listener
first, and restart the connecting instance if necessary.

TCP listener/client roles are independent of the Game Boy serial
master/slave roles. The game decides which cartridge uses the internal
serial clock.

**Example: Tetris**

1. With both instances connected, leave one player at the title/menu screen.
2. Select the two-player option on the other player. That player initiates
   the serial link; the waiting player's screen should change in response.
3. Complete the multiplayer setup on both instances and start the match.

Avoid independently selecting the two-player option on both title screens
at the same time.

### Linking over a local network

The connection uses a numeric IPv4 address and TCP port, written
`address:port` (ports 1–65535). For two different computers on a trusted LAN,
the listener can bind its own LAN address, or bind `0.0.0.0` to listen on all
local IPv4 interfaces:

```sh
./GoodBoy -rom "Tetris.gb" -bgb-listen 0.0.0.0:8765
```

If the listener's actual LAN IP is, for example, 192.168.1.50, the connecting
computer uses:

```sh
./GoodBoy -rom "Tetris.gb" -bgb-connect 192.168.1.50:8765
```

Allow the chosen inbound TCP port through the listener's firewall if
necessary. The client must use the listener computer's reachable address,
not `0.0.0.0` or its own loopback address. Only expose the link on networks
and to peers you trust.

### Linking with BGB

Either emulator can be the TCP listener:

- Start GoodBoy in listener mode as shown above, then use BGB's link-connect
  functionality with the same address and port.
- Alternatively, start BGB's link listener first, then launch GoodBoy in
  connect mode targeting that listener.

In both directions, wait for the listener to exist before initiating the
connection, and only start the in-game multiplayer sequence once the link
is established. The network roles do not dictate who initiates the
in-game transfer.

For rollover-sensitive troubleshooting, use the protocol document and a
packet trace. Freshly started peers are a useful baseline before testing
long-running sessions.

## Command-line options

All options are optional and apply only to the current process. The
command line is parsed once into a central configuration map before SDL
initialization and before the emulation worker starts.

- Both single and double hyphens are accepted (e.g. `-rom` and `--rom`).
- Supply values as separate arguments: `-rom "My games/game.gb"`, not
  `--rom=game.gb`. There is no positional ROM argument.
- Options may appear in any order. Unknown, duplicate, missing or invalid
  options are reported at startup and cause the program to exit.
- Omitting an option selects its default; no settings need to be cleared
  between launches. The old `GOODBOY_*` environment variables are no
  longer used for application options.

Use `./GoodBoy -help` or `.\GoodBoy.exe -help` to print the built-in
option list without opening a window. For example, replace the old
`GOODBOY_MAX_RECOVERY_OVERSPEED=25` setting with the option
`-max-recovery-overspeed 25`. Likewise, replace the old link environment
settings with `-bgb-listen` or `-bgb-connect` followed by the endpoint.
No environment configuration is needed for normal use.

| Switch | Default | Description |
| --- | --- | --- |
| `-rom PATH` | File chooser | Open a ROM directly, quoting paths with spaces. |
| `-help` | Off | Print the list of switches and exit. |

### General host pacing

| Switch | Default | Description |
| --- | --- | --- |
| `-max-recovery-overspeed PERCENT` | `15` | Maximum recovery overspeed, in whole percentage points above nominal speed. Accepts nonnegative decimal integers. Applies both offline and during multiplayer. |

The value is an **addition to 100%**, not the total emulation speed.

| Value | Maximum recovery speed |
| ---: | ---: |
| 0 | 100% (no overspeed) |
| 1 | 101% |
| 10 | 110% |
| 15 | 115% |
| 100 | 200% |
| 200 | 300% |
| 300 | 400% |

For example, to allow a slightly faster recovery after a host stall:

```sh
./GoodBoy -rom game.gb -max-recovery-overspeed 25
```

This permits recovery at up to 125%, not constant 125% gameplay. Audio
headroom, peer constraints and host throughput may reduce the achievable
recovery speed. The default 115% provides relatively gentle recovery.
Larger values may require more noticeable audio recovery splices.

### Link setup and diagnostics

| Switch | Default | Accepted values / purpose |
| --- | --- | --- |
| `-bgb-listen IP:PORT` | Unset | Local IPv4 address and port, e.g. `127.0.0.1:8765`. |
| `-bgb-connect IP:PORT` | Unset | Remote IPv4 address and port. Mutually exclusive with `-bgb-listen`. |
| `-bgb-trace LEVEL` | `0` | 0 = off; 1 = link diagnostics and summaries; 2 = detailed serial/protocol events (omits routine continuous-clock packets); 3 = all packet tracing. |
| `-bgb-wire-offset-512 0 or 1` | `0` | 0 = ordinary wire timestamp origin; 1 = add a 512-second offset to the wire timestamp origin for rollover experiments. Does not advance or change the guest hardware clock. |

Do not specify `-bgb-listen` and `-bgb-connect` simultaneously. The connection
and handshake have separate 10-second deadlines; the listener itself has no
accept deadline.

For normal play, leave `-bgb-trace` and `-bgb-wire-offset-512` at their defaults.
Endpoints must contain a numeric IPv4 address and a port from 1 to 65535;
hostnames such as `localhost` and IPv6 addresses are not currently accepted.
To capture a detailed link trace, set the relevant link endpoint and run:

```sh
./GoodBoy -rom Tetris.gb -bgb-listen 127.0.0.1:8765 -bgb-trace 3 2> goodboy-link.log
```

The same stderr redirection works in PowerShell with `.\GoodBoy.exe`.
Level 2 is usually better for long sessions; level 3 is particularly useful
for investigating clock reports. The 512-second offset is a diagnostic
tool, not a recommended everyday setting or a universal workaround for
another emulator's rollover behavior.

### Advanced link timing

These options adjust transport deadlines and peer pacing policies. They do
not alter the Game Boy's serial bit timing. Millisecond options accept
unsigned decimal integers within the ranges shown; invalid values are
rejected before startup.

| Switch | Default | Range (ms) | Purpose |
| --- | ---: | ---: | --- |
| `-bgb-lead-ms MS` | 2 frames (~33.485 ms) | 0–5000 | Relative peer lead allowance for additional host catch-up; one frame is reserved for ordinary progression. |
| `-bgb-stall-lead-ms MS` | 6 frames (~100.456 ms) | 0–5000 | Separate relative lead threshold for frame-boundary stalls when a valid peer clock stream is available. |
| `-bgb-pace-wait-ms MS` | 10 | 0–100 | Maximum peer pacing service slice. Zero disables peer pacing (both the peer recovery constraint and the discretionary stall gate); mandatory serial waits remain active. |
| `-bgb-stall-timeout-ms MS` | 250 | 1–10000 | No-progress watchdog for the enforced peer gate. Expiry permits bounded progression instead of holding a frame indefinitely. |
| `-bgb-reply-timeout-ms MS` | 250 | 1–10000 | Deadline for a required serial reply. |
| `-bgb-send-timeout-ms MS` | 250 | 1–10000 | Deadline for sending pending link data. |

The default two- and six-frame values use exact guest-clock counts.
Explicit overrides use integer milliseconds instead. The recovery speed
limit remains in effect regardless of these settings.

Most users should keep the defaults. If experimenting with a less
responsive connection, for example, a longer reply or send timeout can
allow additional time for transport completion:

```sh
./GoodBoy -rom Tetris.gb -bgb-connect 127.0.0.1:8765 -bgb-reply-timeout-ms 500 -bgb-send-timeout-ms 500
```

This does not make a slow network faster and can increase the length of a
wait before a connection failure is detected. Raising the stall lead is
different: it allows more relative peer separation rather than extending
a serial deadline.

To return to offline operation and default pacing, omit all link and
pacing switches on the next launch. Options apply only to that process.

## Debugging and development

The project separates its guest hardware implementation from presentation,
audio delivery and network synchronization. Production `.cpp` and `.h` files
in `src/` are discovered automatically by CMake. Adding or removing files
there updates the generated project; keep standalone test programs outside
`src/`. Build and dependency artifacts belong in a separate build directory.

| Source | Responsibility |
| --- | --- |
| [src/cpu.cpp](src/cpu.cpp), [src/cpu_instructions.cpp](src/cpu_instructions.cpp) | CPU execution, instruction timing and bus operations |
| [src/clock_phase.h](src/clock_phase.h), [src/peripheral_clock.h](src/peripheral_clock.h) | Clock positions, event ordering and peripheral dispatch |
| [src/ppu.cpp](src/ppu.cpp) | LCD pipeline, pixel generation and OAM behavior |
| [src/apu.cpp](src/apu.cpp), [src/apu_clock.h](src/apu_clock.h) | Audio channels, timing, mixing and PCM output |
| [src/memory_bus.cpp](src/memory_bus.cpp), [src/cart.cpp](src/cart.cpp) | Memory map, cartridge banking and battery-backed RAM |
| [src/timer.cpp](src/timer.cpp), [src/dma.cpp](src/dma.cpp), [src/rtc.cpp](src/rtc.cpp) | Timer, OAM DMA and RTC |
| [src/serial.cpp](src/serial.cpp), [src/link_bgb.cpp](src/link_bgb.cpp) | Guest serial hardware and BGB-compatible network transport |
| [src/host_pacing.h](src/host_pacing.h), [src/host_audio_pacing.h](src/host_audio_pacing.h), [src/host_audio_stretch.h](src/host_audio_stretch.h) | Host frame pacing and adaptive audio |
| [src/emulator_core.cpp](src/emulator_core.cpp), [src/main.cpp](src/main.cpp) | Core integration, input, worker and SDL application lifecycle |
| [src/options.cpp](src/options.cpp), [src/options.h](src/options.h) | Command-line parsing, validation and shared startup configuration |
| [CMakeLists.txt](CMakeLists.txt) | Cross-platform build and automatic SDL3 dependency resolution |

The optional PPU and APU debug windows and the PPU pixel trace are
compile-time settings in [src/emulator_core.h](src/emulator_core.h):
`CORE_RENDER_PPU_DEBUG`, `CORE_RENDER_APU_DEBUG` and `CORE_PPU_PIXEL_TRACE`.
They are disabled by default; enable the relevant switch and rebuild for
investigation. Keep debugging displays and traces disabled when measuring
normal gameplay performance.

## Accuracy and testing

GoodBoy is developed and regression-tested against hardware-oriented test
ROMs and targeted diagnostic cases, including Blargg, Mooneye, GBMicrotest,
Mealybug, Gambatte's DMG tests, SameSuite, AGE and RTC3test. Hardware traces,
reference screenshots and DMG netlist investigations help distinguish
hardware behavior from assumptions made by a test or another emulator.

See [TESTING.md](TESTING.md) for suite sources, test procedures, expected
results and hardware-revision caveats. Obtain the test ROMs and their
references separately from the linked upstream projects; GoodBoy does not
bundle ROMs or an automated regression harness. In particular, rebuild
GBMicrotest from source: some of the distributed compiled ROMs are stale or
defective.

### Test suite results

The following results summarize the selected DMG test coverage. The main
rows are from the headless regression of the continuous-clock reply-wait
revision (23 December 2026); results marked *earlier reference audit* are
preserved from the reference results documented in TESTING.md.

| Test suite | Result | Coverage and notes |
| --- | ---: | --- |
| Blargg | **43/44** | CPU, instruction and memory timing, HALT, sound and OAM corruption; one incomplete standalone OAM test, covered by the passing combined ROM. |
| Mooneye | **94/94** | Selected DMG acceptance and cartridge tests; nine other-model entries excluded in the reference selection. |
| Mooneye (wilbertpol) | **95/95** | Earlier reference audit; 11 excluded entries. |
| GBMicrotest (rebuilt) | **481/483** | 99.6% of automatically scored cases; two original test-oracle mismatches and 30 additional manual cases. |
| Gambatte DMG hardware tests | **1,873/1,873** | 1,651 numeric, 133 image and 89 audio cases matched their expected results. Includes undefined-opcode CPU lockup tests scored by their numeric output. |
| Mealybug Tearoom | **24/24** | Exact pixel matches against two DMG-CPU B and 22 DMG-blob references; also 24/24 with debug rendering enabled. |
| SameSuite | **5/5** | Selected DMG cases; 73 other entries excluded by the reference DMG selection. |
| AGE register tests | **10/11** | One mismatch against the DMG-CPU C OAM test, a different hardware revision. |
| AGE visual tests | **2/3** | One differing image in the DMG-C palette-write test. |
| dmg-acid2 | **Pass** | Exact reference image in an earlier reference audit. |
| RTC3test | **3/3 pages matched** | Basic, range and sub-second-write result screens matched the previous regression; this is a differential check, not an independent hardware-oracle score. |

The two source-built GBMicrotest discrepancies are
`halt_op_dupe_delay` and `stat_write_glitch_l154_d`. Both unexpected
readbacks were independently reproduced in the DMG-CPU B gate-level
model (dmg-sim). A separate diagnostic run with corrected expected values
passes 483/483 scored cases, but the original suite result remains
481/483. The 30 manual cases are not counted as passes or failures.

The continuous-clock reply-wait revision was regression-tested with
**2,594 ROM executions**, including debug-rendering repeats and RTC pages.
All recorded result sets matched the preceding revision. Separate socket,
serial timing, host recovery and two-instance gameplay tests covered the
network path. These are historical regression results, not a newly executed
suite on the cleaned source-only checkout.

These results apply to the selected test ROMs and their specific hardware
oracles. Suites contain differing numbers of tests, different target
revisions and sometimes overlapping coverage; their results should not
be combined into a single hardware-accuracy percentage. They are not a
claim of complete hardware accuracy or validation of every Windows/BGB
combination. See [TESTING.md](TESTING.md) for suite sources, result
conventions, known discrepancies and reproduction guidance.

When changing the emulator, preserve guest timing and compare hardware
test results before and after the change. Test ordinary games as well:
accuracy, runtime performance, presentation, host audio and link recovery
are distinct properties that need their own verification.

## Project

GoodBoy development builds on the original
[GoodBoy repository](https://github.com/TheDrudgerist/GoodBoy) and its
[oppernerd fork](https://github.com/oppernerd/GoodBoy). This README describes
the extended, clock-phase-based fork with the current host pacing and serial
link implementation.
