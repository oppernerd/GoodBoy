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

### Building on Windows

The repository includes a Visual Studio solution and SDL3 development files.

Requirements:

- Visual Studio 2022 with the Desktop development with C++ workload (MSVC v143).
- Windows SDK.
- SDL3 headers, import library and runtime DLL for the selected architecture.
  The project includes SDL3 development dependencies.

Open `GoodBoy.sln`, select **Release** and the desired platform, and build.
Alternatively, run the following in a Visual Studio Developer PowerShell
from the repository root:

```powershell
msbuild GoodBoy.sln /m /p:Configuration=Release /p:Platform=x64
.\Runtime_x64\GoodBoy.exe
```

For the 32-bit build, select the solution's `x86` platform (the project's
`Win32` configuration) and use the `Runtime_x86` directory.
Make sure the matching SDL3.dll is available beside the executable (copy a
matching runtime into the output directory if necessary). Do not use the
32-bit DLL with a 64-bit executable.

### Running a game

1. Launch GoodBoy.
2. Select a Game Boy ROM in the file picker.
3. Play using the keyboard or a connected gamepad.
4. Close the emulator normally to persist battery-backed cartridge data.

The desktop application starts from an initialized DMG post-boot state.
A separate Nintendo boot ROM is not required. ROM selection is through the
file picker rather than a positional command-line ROM argument.

Use ROMs you are entitled to use. Games are not included with the emulator.

When applicable, GoodBoy stores battery-backed RAM in a `.sav` file and
MBC3 clock state in a `.rtc` file alongside the ROM, using the same base
filename. Use separate ROM directories for simultaneous emulator instances
if the cartridges save persistent data, to avoid competing writes.

### Controls

| Game Boy input | Keyboard | Gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad or left analog stick |
| A | A | South face button |
| B | S | East face button |
| Start | Enter | Start |
| Select | Space | Back |

Keyboard and gamepad inputs can be combined. To customize them, create a
`goodboy.keys` or `goodboy.pad` text file beside the executable. The format is
`Action = input name`. Unspecified actions retain their defaults.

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

GoodBoy reads environment variables at startup (the BGB timing and diagnostic
settings are applied when opening the link). Set them in the shell that will
launch the process. The examples below use **PowerShell**; choose any free
TCP port in place of 8765 if needed.

### GoodBoy to GoodBoy on the same computer

Open two separate PowerShell windows in the directory containing GoodBoy.exe.

**Window 1 — listener:**

```powershell
Remove-Item Env:GOODBOY_BGB_CONNECT -ErrorAction SilentlyContinue
$env:GOODBOY_BGB_LISTEN = '127.0.0.1:8765'
.\GoodBoy.exe
```

Select the ROM and wait for the console to report that it is listening.
The listener can continue emulating while waiting for an incoming connection;
there is no accept timeout.

**Window 2 — connecting peer:**

```powershell
Remove-Item Env:GOODBOY_BGB_LISTEN -ErrorAction SilentlyContinue
$env:GOODBOY_BGB_CONNECT = '127.0.0.1:8765'
.\GoodBoy.exe
```

Select the same or a compatible multiplayer ROM. The client should connect
to the already-running listener. Wait for the link handshake to finish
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

```powershell
$env:GOODBOY_BGB_LISTEN = '0.0.0.0:8765'
Remove-Item Env:GOODBOY_BGB_CONNECT -ErrorAction SilentlyContinue
.\GoodBoy.exe
```

If the listener's actual LAN IP is, for example, 192.168.1.50, the connecting
computer uses:

```powershell
$env:GOODBOY_BGB_CONNECT = '192.168.1.50:8765'
Remove-Item Env:GOODBOY_BGB_LISTEN -ErrorAction SilentlyContinue
.\GoodBoy.exe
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

## Environment variables

All settings are optional. Leaving them unset gives the normal offline
experience or the recommended link defaults, depending on whether a link
endpoint is provided.

### General host pacing

| Variable | Default | Description |
| --- | --- | --- |
| `GOODBOY_MAX_RECOVERY_OVERSPEED` | `15` | Maximum recovery overspeed, in whole percentage points above nominal speed. Accepts nonnegative decimal integers. Applies both offline and during multiplayer. |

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

```powershell
$env:GOODBOY_MAX_RECOVERY_OVERSPEED = '25'
.\GoodBoy.exe
```

This permits recovery at up to 125%, not constant 125% gameplay. Audio
headroom, peer constraints and host throughput may reduce the achievable
recovery speed. The default 115% provides relatively gentle recovery.
Larger values may require more noticeable audio recovery splices.

### Link setup and diagnostics

| Variable | Default | Accepted values / purpose |
| --- | --- | --- |
| `GOODBOY_BGB_LISTEN` | Unset | Local IPv4 address and port, e.g. `127.0.0.1:8765`. |
| `GOODBOY_BGB_CONNECT` | Unset | Remote IPv4 address and port. Mutually exclusive with LISTEN. |
| `GOODBOY_BGB_TRACE` | `0` | 0 = off; 1 = link diagnostics and summaries; 2 = detailed serial/protocol events (omits routine continuous-clock packets); 3 = all packet tracing. |
| `GOODBOY_BGB_WIRE_OFFSET_512` | `0` | 0 = ordinary wire timestamp origin; 1 = add a 512-second offset to the wire timestamp origin for rollover experiments. Does not advance or change the guest hardware clock. |

Do not set LISTEN and CONNECT simultaneously in one process. The connection
and handshake have separate 10-second deadlines; the listener itself has no
accept deadline.

For normal play, leave TRACE and WIRE_OFFSET_512 at their defaults.
To capture a detailed link trace, set the relevant link endpoint and run:

```powershell
$env:GOODBOY_BGB_TRACE = '3'
.\GoodBoy.exe 2> goodboy-link.log
```

Level 2 is usually better for long sessions; level 3 is particularly useful
for investigating clock reports. The 512-second offset is a diagnostic
tool, not a recommended everyday setting or a universal workaround for
another emulator's rollover behavior.

### Advanced link timing

These options adjust transport deadlines and peer pacing policies. They do
not alter the Game Boy's serial bit timing. Millisecond options accept
unsigned decimal integers within the ranges shown; invalid values use
their defaults.

| Variable | Default | Range (ms) | Purpose |
| --- | ---: | ---: | --- |
| `GOODBOY_BGB_LEAD_MS` | 2 frames (~33.485 ms) | 0–5000 | Relative peer lead allowance for additional host catch-up; one frame is reserved for ordinary progression. |
| `GOODBOY_BGB_STALL_LEAD_MS` | 6 frames (~100.456 ms) | 0–5000 | Separate relative lead threshold for frame-boundary stalls when a valid peer clock stream is available. |
| `GOODBOY_BGB_PACE_WAIT_MS` | 10 | 0–100 | Maximum peer pacing service slice. Zero disables peer pacing (both the peer recovery constraint and the discretionary stall gate); mandatory serial waits remain active. |
| `GOODBOY_BGB_STALL_TIMEOUT_MS` | 250 | 1–10000 | No-progress watchdog for the enforced peer gate. Expiry permits bounded progression instead of holding a frame indefinitely. |
| `GOODBOY_BGB_REPLY_TIMEOUT_MS` | 250 | 1–10000 | Deadline for a required serial reply. |
| `GOODBOY_BGB_SEND_TIMEOUT_MS` | 250 | 1–10000 | Deadline for sending pending link data. |

The default two- and six-frame values use exact guest-clock counts.
Explicit overrides use integer milliseconds instead. The recovery speed
limit remains in effect regardless of these settings.

Most users should keep the defaults. If experimenting with a less
responsive connection, for example, a longer reply or send timeout can
allow additional time for transport completion:

```powershell
$env:GOODBOY_BGB_REPLY_TIMEOUT_MS = '500'
$env:GOODBOY_BGB_SEND_TIMEOUT_MS = '500'
```

This does not make a slow network faster and can increase the length of a
wait before a connection failure is detected. Raising the stall lead is
different: it allows more relative peer separation rather than extending
a serial deadline.

To return to normal offline operation and default pacing in the current
PowerShell window, remove the GoodBoy environment variables before
launching again:

```powershell
Get-ChildItem Env:GOODBOY_* | ForEach-Object {
    Remove-Item -LiteralPath ("Env:" + $_.Name)
}
.\GoodBoy.exe
```

PowerShell environment assignments apply to that shell and its child
processes; they do not automatically change an already running instance.

## Debugging and development

The project separates its guest hardware implementation from presentation,
audio delivery and network synchronization.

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

See [TESTING.md](TESTING.md) for the test procedures, expected results and
hardware-revision caveats. In particular, rebuild GBMicrotest from source:
some of the distributed compiled ROMs are stale or defective.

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

The latest continuous-clock reply-wait change was regression-tested in a
headless portability harness with **2,594 ROM executions**, including the
debug-rendering repeats and RTC pages. All seven result CSVs matched the
preceding revision. Separate socket, serial timing, host recovery and
two-instance gameplay tests covered the network path.

These results apply to the selected test ROMs and their specific hardware
oracles. Suites contain differing numbers of tests, different target
revisions and sometimes overlapping coverage; their results should not
be combined into a single hardware-accuracy percentage. They are not a
claim of complete hardware accuracy or validation of every Windows/BGB
combination. See [TESTING.md](TESTING.md) for the full selection,
known discrepancies, excluded cases and reproduction instructions.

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
