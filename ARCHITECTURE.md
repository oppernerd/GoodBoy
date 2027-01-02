# GoodBoy architecture

GoodBoy is a behavioral emulator of Game Boy and Game Boy Color hardware.
Its organizing principle is that **time, observation and the host's delivery
of output are different things**. The guest has hardware clocks and signals;
a CPU bus operation observes them at particular boundaries; the host
displays frames and plays sound at a pace determined by its own clock.

The core is written in C++20. SDL3 and Dear ImGui supply the desktop frontend and host
devices. The physical revision and operating mode are chosen at cartridge
load; the timing model is not switched to a less accurate one during
gameplay. GoodBoy uses hardware research (including netlist-informed DMG
investigations) to derive signal behavior, rather than evaluating a
complete transistor-level netlist on each clock.

For building, options and feature support see [README.md](README.md).
For hardware-reference results, regression methodology and remaining
uncertainties see [TESTING.md](TESTING.md). The two network protocols are
described separately in [BGB-protocol.md](BGB-protocol.md) and
[LINK-IR.md](LINK-IR.md).

## 1. The main execution path

The application is split into host integration and the emulated machine.
The emulation worker owns the guest state. Its CPU runs instructions,
halts or services DMA/interrupts and requests clock windows from the
core. Those windows advance the hardware. Memory operations are
observations made **on that same timeline**, not an independent clock.

```text
SDL main thread / presentation / input
         | input events                 ^ completed video frames
         v                              |
     emulator_core — worker, frame accounting, host delivery
         |
         v
     CPU / instruction helpers
         |                    ^
         | clock windows      | IF / IE, bus data, DMA stalls
         v                    |
     phase scheduler ---------+-------------------------------+
         |                    |                               |
   timer / DIV          PPU / LCD                       serial hardware
         |              |       |                           |
         +--> APU       |       +--> VRAM DMA               +--> BGB transport
         |              |              |                           (host TCP)
         +--> serial    +--> STAT/IRQ  +--> memory arbitration
         |
         +--> IF / IRQ

     CPU + DMA -> memory_bus -> mapped RAM / ROM / I/O / cartridge
                                              |
                                              +--> mapper / RTC / IR / EEPROM

     Completed dots -> RTC divider (direct clock delivery)
                    -> frame counter -> input, frame pacing and link servicing
     Native APU PCM -> host recovery/stretch -> SDL audio stream
```

Arrows show dependencies rather than a fixed sequence of simultaneous
hardware actions. A timer edge, for example, can change both TIMA
and the APU's divider-derived input. A PPU state change can both raise
an interrupt and request VRAM DMA. The core accounts for elapsed time
once, even when several devices observe the same edge.

### Main source areas

| Responsibility | Implementation |
| --- | --- |
| Application lifecycle, worker, presentation, input and frame accounting | [main.cpp](src/main.cpp), [frontend_session.cpp](src/frontend_session.cpp), [emulator_core.cpp](src/emulator_core.cpp), [gfx.cpp](src/gfx.cpp), [presentation.h](src/presentation.h) |
| CPU instruction execution, machine-cycle and bus timing | [cpu.cpp](src/cpu.cpp), [cpu_instructions.cpp](src/cpu_instructions.cpp), [cpu_routines.h](src/cpu_routines.h) |
| Explicit clock positions, shared signal primitives, DMG scheduler | [clock_phase.h](src/clock_phase.h), [peripheral_clock.h](src/peripheral_clock.h) |
| Physical revision and CGB clock domains | [hardware_model.h](src/hardware_model.h), [cgb_clock.h](src/cgb_clock.h), [cgb_peripheral_clock.h](src/cgb_peripheral_clock.h) |
| Address decoding, bus restrictions and DMA | [memory_bus.cpp](src/memory_bus.cpp), [dma.cpp](src/dma.cpp) |
| Timer, interrupt arbitration and serial | [timer.cpp](src/timer.cpp), [interrupts.cpp](src/interrupts.cpp), [serial.cpp](src/serial.cpp) |
| Video and audio hardware | [ppu.cpp](src/ppu.cpp), [apu.cpp](src/apu.cpp), [apu_clock.h](src/apu_clock.h) |
| Cartridge, mapper and persistent RTC | [cart.cpp](src/cart.cpp), mapper files under [src](src/), [rtc.cpp](src/rtc.cpp) |
| Save-state schema, archive and rewind | [`save_state.h`](src/save_state.h), [`state_storage.cpp`](src/state_storage.cpp), [`rewind_history.h`](src/rewind_history.h), subsystem state functions, [`emulator_core.cpp`](src/emulator_core.cpp) |
| Offline cheat rules and profile | [cheats.cpp](src/cheats.cpp), [cheats.h](src/cheats.h), [frontend_cheats_ui.h](src/frontend_cheats_ui.h) |
| CPU/memory breakpoints and inspection | [`cpu_debugger.h`](src/cpu_debugger.h), [`cpu_disassembly.h`](src/cpu_disassembly.h), [`memory_debugger.h`](src/memory_debugger.h), [`frontend_session.cpp`](src/frontend_session.cpp) |
| Host ROM library and identity | [host_rom_library.h](src/host_rom_library.h), [frontend_rom_library.h](src/frontend_rom_library.h), [host_rom_identity.h](src/host_rom_identity.h) |
| Battery backup and restore | [battery_backup.cpp](src/battery_backup.cpp), [frontend_battery_backup.h](src/frontend_battery_backup.h), [cart_persistence.h](src/cart_persistence.h) |
| Input movies and inspection | [input_movie.cpp](src/input_movie.cpp), [frontend_movie_inspector.h](src/frontend_movie_inspector.h) |
| Host configuration, input, window positions and shortcuts | [`frontend_preferences.h`](src/frontend_preferences.h), [`frontend_settings_ui.h`](src/frontend_settings_ui.h), [`host_config.h`](src/host_config.h), [`host_debug_positions.h`](src/host_debug_positions.h), [`host_hotkeys.h`](src/host_hotkeys.h) |
| Host display, GPU/compatibility presentation and screenshots | [`host_display.h`](src/host_display.h), [`frontend_chrome.h`](src/frontend_chrome.h), [`frontend_sdl_gpu.h`](src/frontend_sdl_gpu.h), [`gfx.cpp`](src/gfx.cpp), [`gfx_gpu_viewers.h`](src/gfx_gpu_viewers.h), [`host_screenshot.cpp`](src/host_screenshot.cpp) |
| Host timing and audio delivery | [host_pacing.h](src/host_pacing.h), [host_audio_pacing.h](src/host_audio_pacing.h), [host_audio_stretch.h](src/host_audio_stretch.h) |
| External link devices and network transports | [`link_bgb.cpp`](src/link_bgb.cpp), [`gb_printer.cpp`](src/gb_printer.cpp), [`link_ir.cpp`](src/link_ir.cpp), [`frontend_session.cpp`](src/frontend_session.cpp) |

### Desktop frontend and session boundaries

The SDL main thread owns the rendering backend and Dear ImGui context.
Both renderers are built unconditionally. The default path is SDL_GPU
with the pinned ImGui docking branch's platform viewports. Independent
floating diagnostic and printer windows share the main ImGui context and
GPU device; their title bars and widgets are rendered by ImGui rather
than embedding a second application renderer in each window.

At startup the existing SDL_Renderer window is kept until the candidate
GPU window, device and both ImGui backends are initialized successfully.
GPU/platform-viewport initialization failures (including Wayland) leave
the compatibility window in use. `--sdl-renderer` skips the GPU attempt.
That path creates separate SDL diagnostic/preview windows with the same
compact ImGui widget layouts; each has its own local ImGui context and
SDL_Renderer. The native window decorations are compositor-owned. The
raw SDL canvas remains available if an auxiliary ImGui backend cannot
initialize. A GPU presentation error after startup is reported rather
than silently switching resources while rendering; restart with the
compatibility flag. Neither backend changes guest execution.
The UI is a consumer, never a guest clock source. It reads a snapshot of
the active session, including model, compatibility, CPU speed and link
state, and draws the latest LCD texture from the existing presentation
mailbox. The framebuffer packing is shared with the legacy presentation
entry point; emulated PPU fetch, FIFO and shifter work is unchanged.

Menu commands cross a host-only command mailbox to the emulation worker
([`frontend_session.cpp`](src/frontend_session.cpp)). The worker owns guest
hardware and the link transport. It executes lifecycle commands between
scheduler slices; independent pause, diagnostic, fast-forward and rewind
requests are synchronized at safe boundaries. The main thread receives a status
snapshot and presentation mailboxes, not mutable CPU, cartridge, RTC or
socket structures. SDL events received on other threads are copied for
delivery on the UI thread. Keyboard input consumed by the GUI does not
become a game key press; releases remain available to prevent stuck controls.

A ROM replacement first reads and validates the new ROM into a staging
buffer. Only then does the worker run the existing shutdown path, ending
the old link and saving RTC/SRAM, commit the new ROM and restore the
normal initialization state. New cartridge sessions reset the mapper
bank/enable latches and backing RAM before loading existing battery data.
The LCD mailbox publishes a new blank frame rather than displaying a
frame from the previous cartridge. Reset is the same power-cycle path;
model/compatibility choices apply at load/reset rather than changing
hardware domains in flight. Compatible link attachments established with
no cartridge loaded can survive the first load, including a pre-attached
Mobile Adapter. The resolved model and compatibility mode determine whether
the device can remain attached; incompatible devices detach before guest
serial initialization. A failed ROM preparation leaves the previous session
intact. Replacing an already-loaded cartridge ends its old session.

The ROM library scans selected host directories with cancellable background
work, obtains cartridge identity through passive preparation and retains
individual paths even when identities match. Launches follow the ordinary
worker load path. Library history and preferences are host-only. Battery
backups operate on existing persistent sidecars with the cartridge closed
and links disconnected. A checksummed archive identifies the ROM and mapper
layout, includes explicit absence of applicable files, and preserves RTC
timestamps. Restore validates identity, paths and payloads, writes a safety
backup and stages replacements with rollback; it neither restores a guest
state nor advances the RTC.

The effective pause is the union of manual pause, the Preferences dialog
and the peer's pause state. Only locally originated reasons are advertised
to the peer; a received pause is not echoed back as a local request.
Closing Preferences releases only its own reason. An empty or paused
session sleeps on a condition variable when disconnected and continues
host-only protocol polling when networking is active. Neither path
advances emulated hardware. If a link callback is waiting at a precise
serial edge, the worker can service pause and transport events while
keeping that callback stack alive; operations unsafe at that edge are
rejected rather than unwinding and fabricating a completed transfer.
Explicit disconnect/close and quit can cancel the host wait. See
[host execution policies](#pausing-frame-advance-and-fast-forward) and
[serial networking](#serial-networking).

#### Configuration and input ownership

The unified INI configuration is parsed by [`host_config.h`](src/host_config.h)
and [`frontend_preferences.h`](src/frontend_preferences.h). It contains
host preferences, recent ROMs, cartridge inputs, emulator shortcuts and
SDL controller database records or file references. If the unified file
does not exist, the legacy keyboard/gamepad files and controller database
are used as migration input. Creation preserves the effective legacy
bindings and imports the existing database by reference. Once the unified
file exists, omitted sections use built-in defaults, not a second implicit
legacy override.

Preferences operates on a draft and requests its own pause. Editing is
gated on acknowledgement of that pause; Save validates the proposed
bindings and settings before applying them, while Cancel discards the
draft. Input maps can be replaced without restarting; live pressed
controls are handled at the input boundary rather than modifying guest
joypad registers on the UI thread. Emulator hotkeys are distinct from
Game Boy inputs. Keyboard chords match modifiers exactly; gamepad
hotkeys cannot claim the same controls assigned to Game Boy actions.
Windows file-association registration is an immediate per-user host
operation, independent of the draft's Save/Cancel operation.

Per-ROM preferences use optional presentation, input and hardware groups
in the same INI, under a ROM-identity key derived from size and ROM hash
(and mapping bytes where applicable). Global preferences remain editable
with a cartridge loaded. Effective values overlay only the selected
groups; changes to overridden presentation fields cannot leak into the
next ROM's global defaults. Hardware overrides resolve through the
ordinary load/reset request, with explicit launch selection taking
precedence. Identity and preferences are host-only, not guest-state
or RTC data.

The configuration is also the single store for host window placement;
ImGui INI persistence is disabled. `WindowWidth`, `WindowHeight`,
`WindowScale`, `WindowX`, `WindowY`, `WindowMaximized` and `Fullscreen`
under `[options]` record the last normal/main-window geometry and mode.
`[debug_windows]` records `PPU`, `APU`, `CPU` and `Memory` desktop
coordinate pairs. [`host_debug_positions.h`](src/host_debug_positions.h)
contains the host-only position types, and `gfx.cpp` validates positions
against the usable bounds of connected displays. Negative coordinates
are valid; stale off-screen locations are not restored. Wayland leaves
placement to the compositor and does not replace saved global positions.

The main UI restores its normal position and size before maximizing or
entering fullscreen; minimized, fullscreen and maximized dimensions do
not overwrite the normal rectangle. Both GPU viewport and SDL_Renderer
viewers report their positions through the same configuration path.
Positions are saved through the normal exit/configuration writer; they
do not serialize guest debugger data or automatically reopen windows.
Preferences, About, network dialogs and the printer preview are excluded.
Unknown configuration entries and existing input/database definitions
are preserved.

#### Display, screenshot and notification boundaries

The guest always produces a 160 × 144 image with native DMG or RGB555
color information. The host chooses the DMG display palette (not a CGB
palette override), packs pixels and fits the LCD into the drawable
area with a single aspect-preserving calculation. The Game Boy Light
option is a blue-green host palette, not a new hardware model; both
renderers, screenshots and monochrome slot previews share the palette
mapping. Window-scale presets
choose window dimensions, not integer-only rendering. Visible fixed
bars reserve space; auto-hidden bars overlay the LCD without resizing
it when revealed. Cursor and bar timers use host/UI time, even while
guest time is stopped.

Screenshot capture uses the same LCD fit and an RGB copy of the
published framebuffer, including its display palette. A separate host
writer generates the nearest-neighbor-scaled PNG beside the ROM,
exclusively creating a numbered filename so existing screenshots are
not overwritten. It neither requests a guest frame nor holds the
presentation lock during file I/O. It excludes bars, black borders,
toasts and other windows. Success and errors return to the frontend;
transient notifications are host-only. A pending screenshot write is
joined at exit.

## 2. Clock phases: time is not the same as an observation

An ordinary SM83 machine cycle is four CPU T-clocks. On DMG the
T-clock rate is 4,194,304 Hz. Executing a whole operation and then
advancing the peripherals by its cycle count can be inadequate: an
I/O write or a bus sample may have to occur **inside** that window.

[`clock_phase.h`](src/clock_phase.h) provides a common vocabulary:

```text
 One CPU T-clock
 +---------------------------------------------------------------+
 before_tick -> after_timer -> after_ppu -> after_apu
                                      -> after_dma -> after_serial -> after_tick
```

These are ordered observation points, not extra oscillator ticks or a
claim that the real chip's subsystems run sequentially. In CGB mode
a dot may occur at a different point relative to the CPU edge; the
same CPU-relative observation vocabulary is applied to the appropriate
physical clock-domain state.

A clock position contains the clock within a bounded window and the
phase at which an action is required. `after_tick` names a completed
clock boundary; an interior phase refers to the containing T-clock.
The shared event runner advances the unobserved prefix, makes the
observation, and runs the rest of the window. Events at the same
position retain caller ordering.

For example, the following schematic use of the actual timeline API
advances exactly four CPU T-clocks, with a sample inside clock three:

```cpp
clock_execute_at(4, {3, clock_phase::after_timer}, [&] {
    // Observe the register or signal at the required boundary.
});
```

The observation does not add a clock. Ordinary before/after-clock
observations and windows without internal observations can use bulk
paths. Only the necessary T-clock goes through the explicit interior
phase dispatcher.

`clock_execute_events` and the event-cursor helpers support multiple
sorted actions, including independent actions at coincident positions.
`clock_window<N>` tracks a partly consumed window so a retained fetch
tail can be handed to the next owner without counting it twice.

### Local hardware state

The phase vocabulary is distinct from the **local** primitives in the
same header: retained and transparent latches, precharged buses,
pulse and data latches, one-shots, delayed events, ripple counters,
edge detectors and quiet certificates.

These primitives do not advance guest time themselves. Their owner
decides which edge clocks a counter, which gate opens a latch, which
condition resets it and in what order coincident events are consumed.
A held signal must not be substituted by a consuming pulse. This is
especially important for interrupt sources, DMA ownership, OAM
selection and pixel/PCM latches.

## 3. From an instruction to hardware and back

The CPU is responsible for instruction execution and the point at
which an operand or interrupt becomes observable. The memory bus is
responsible for decoding the address and returning or committing the
data that the hardware allows at that point. The peripheral
scheduler is responsible for moving all live clock domains to it.

### Opcode fetch, operands and bus writes

1. The CPU fetch logic in `cpu.cpp` selects the fetch window and
   samples pending interrupt pins where the CPU would observe them.
   Some fetch tails remain pending until the next operation; the
   window owner must flush or hand them off exactly once.
2. The instruction handlers use machine-cycle helpers, including
   `cpu_read_pc_mcycle`, `cpu_read_mcycle`, `cpu_write_mcycle`,
   IDU cycles and idle M-cycles. A hardware-sensitive read or write
   has an explicit sample, commit or strobe position.
3. The clock-position runner calls `core_advance_cpu_clocks` for
   ordinary spans or `core_advance_cpu_clock_phased` for an interior
   observation. The core chooses the physical DMG or CGB scheduler.
4. The memory-bus operation runs at the requested position.
   `memory_bus.cpp` handles banking, device register decoding,
   VRAM/OAM accessibility, DMA bus conflicts and undriven regions.
   The access therefore sees the state of the peripherals at that
   instant, rather than their state at instruction entry or exit.
5. The remaining clocks advance, and the CPU consumes the sampled
   data or continues the instruction. A DMA grant or interrupt at an
   eligible boundary can alter the next step.

An ordinary ROM fetch can use a cached ROM-window pointer. A write to
an LCD register, by contrast, may affect a pending PPU latch and
invalidate a drawing certificate. Both use the same timeline; the
faster mapping does not bypass CPU/PPU/DMA access rules.

### Example: the timer, APU and interrupt controller

The guest timer's divider is not a host timer. DIV advances on
the appropriate physical CPU clock. The selected TAC tap's transition
can increment TIMA; an overflow has its own reload/interrupt
lifetime. A write to DIV can change the input abruptly and therefore
supply an edge as well as clearing a counter.

The same divider also supplies serial and APU-related timing.
`timer.cpp` coordinates DIV writes with `apu_on_cgb_div_write`,
serial divider-reset handling and the dedicated CGB speed-switch reset
path. A quiet timer interval must therefore exclude relevant shared
divider events even if no game is currently polling TIMA.

When a timer reload, STAT condition, VBlank, serial completion or
joypad event raises an interrupt, the interrupt controller updates IF.
The CPU samples the enabled pending requests at its own fetch/HALT
observation points, not at an arbitrary host frame boundary. IRQ
acknowledgement has revision/domain-specific behavior where necessary,
including the CGB ACK release tail. Interrupt acceptance and the
device's interrupt generation are two different operations.

### Example: PPU, OAM DMA and VRAM DMA

The PPU scans OAM, reads tile map/bitplane data, shifts pixels and
drives LCD timing. Changes in LCD mode and coincidence conditions
also drive STAT interrupt logic and affect memory access apertures.

OAM DMA has its own startup, running and release events. The CPU,
PPU and DMA can observe different bus ownership signals; CPU bus
blocking is not a substitute for the PPU's DMA-run latch. Physical
DMG also models OAM corruption associated with bus/IDU activity.
CGB does not inherit the DMG OAM bug.

Native CGB VRAM DMA has a separate controller from OAM DMA.
The PPU's HBlank request is generated at the appropriate raster
aperture, then the CPU captures the request and grants the transfer
at its applicable boundary. The controller handles GDMA, HDMA,
HALT/STOP and speed switching, VRAM ownership and simultaneous OAM
DMA interactions. A live or pending transfer can therefore veto a
CPU quiet span or a fused PPU span. Memory mapping and DMA arbitration
remain separate: the decoded source bank still matters when the
bus is granted.

### HALT and STOP are not host sleeps

Once the CPU is settled in HALT, it no longer issues an
ordinary opcode fetch or bus access every M-cycle. Its wake
flip-flop must nevertheless observe pending interrupt
requests at the original M-cycle aperture, and the timer,
PPU, APU, serial and DMA logic continue to run as appropriate.
This creates a particularly useful opportunity to widen
the scheduler window without changing the CPU's behavior.

#### Interrupt generation, HALT wake and interrupt entry

These are three different events:

1. A peripheral produces a request at its own hardware
   aperture. For example, the timer raises IF when its
   overflow/reload pipeline reaches the request edge, not
   simply when TIMA first wraps to zero. A rising STAT
   source drives the STAT request; a held STAT line does
   not repeatedly regenerate it.
2. The CPU samples the five enabled request pins,
   `IE & IF & 0x1f`, at the HALT wake aperture. This is
   independent of IME: an enabled request can leave HALT
   with IME clear.
3. Interrupt entry, if enabled by IME and the appropriate
   CPU boundary, uses its separate fetch, vector selection,
   acknowledge/reset and stack-write phases. An IF update
   does not itself execute an interrupt handler.

The settled HALT loop (`cpu_halt_count == 1`) invokes
`cpu_sample_halt_wake()` for an ordinary four-T-clock
machine cycle. Its observation point depends on the
physical hardware and operating speed:

| CPU path | Wake sample for a full, already-halted M-cycle | Cycle completion |
| --- | --- | --- |
| DMG | End of T4, after the peripheral steps and core clock accounting. | T4 |
| Physical CGB, normal speed (including compatibility) | T3, at `clock_phase::after_timer`, before the PPU step. | T4 |
| Native CGB, double speed | T4, at `clock_phase::after_timer`, before any coincident PPU step. | T4 |

The CGB sample is an interior event in that T-clock, not
an extra clock. In normal speed the entire M-cycle is
still retired after the T3 sample. This matters when an
interrupt source asserts at the sample's timestamp: a
timer request raised by that T-clock's timer step can
already be visible to CGB, while a request raised by a
subsequent coincident PPU step cannot. The latter remains
pending for a later CPU observation.

HALT decode and the first M-cycle after decoding HALT
are intentionally excluded from the settled-loop shortcut.
The decode observes the wake latch using its retained
fetch tail; an already-pending request can inhibit the
overlapping PC increment (the HALT bug). The next
opcode-prefetch cycle observes requests at the T2
data-phase handoff and carries that result to the closing
M-clock edge. A request appearing after T2 must not be
substituted for the previously sampled result at T4.
These special paths also retain the real opcode-bus/OAM
observations and native CGB HDMA sleep/wake interactions.

#### How the safe HALT window is calculated

The optimization in `cpu_try_halt_quiet()` does not predict
the exact future interrupt-service timestamp. Instead, it
proves that every wake observation in a bounded prefix
would return zero. Since each of those full M-cycles would
leave the CPU in the same halted state, their individual
CPU dispatches can be removed.

Admission first rejects a current enabled interrupt, an
active BGB link, non-idle OAM DMA (including pending startup
or release events), or an insufficient frame budget. On
physical CGB it also rejects CPU holds, pending interrupt
ACK release, and pending/requested/running VRAM DMA.
This is deliberately conservative; it does not try to
deduce from IE that a particular peripheral event can
safely be ignored.

The remaining bounds come from the already-maintained
hardware certificates. Let `d` be the opening internal
16-bit DIV coordinate, `P` the serial-divider latch period,
`B` the remaining guest-frame budget in dots, `L` the PPU's
certified HALT-safe dot count, and `s` the speed shift (1 only
for physical CGB double speed, otherwise 0).

| Boundary | Maximum candidate CPU T-clocks |
| --- | --- |
| Host/input frame boundary | `min(B - 1, 252) << s` |
| PPU observation boundary | `L << s` |
| Timer/divider certificate | `uint16_t(timer_quiet_through - d)` |
| Next serial divider-latch edge | `P - 1 - (d & (P - 1))` |
| Eight-bit scheduler-window limit | 252 |

Take the minimum and round **down** to a whole CPU
M-cycle (a multiple of four). In condensed form,
with the admission checks omitted:

```cpp
unsigned span = std::min(dot_budget - 1, 252u) << shift;
span = std::min(span, unsigned(ppu_halt_quiet_dots()) << shift);
span = std::min(span, unsigned(uint16_t(timer_quiet_through - div)));
span = std::min(span, period - 1 - unsigned(div & (period - 1)));
span = std::min(span, 252u) & ~3u;
```

The actual function uses at least eight clocks for a DMG
batch and four for CGB; below that threshold it returns
false and the ordinary HALT M-cycle runs. The frame
boundary is excluded because `core_on_frame()` applies
queued joypad input and can create a guest interrupt.
A connected BGB transport is excluded rather than
assuming that no external serial observation can arrive.

The timer bound is especially inexpensive. Its last quiet
DIV coordinate is already available in `timer_quiet_through`.
When rearming, the timer uses the bit mask for the next
possible physical event:

- Mask 255 for the next DIV byte wrap, or a slower TAC
  selection which cannot precede that wrap.
- Mask 15 or 63 for the faster enabled TAC selections
  with periods 16 or 64 CPU clocks.
- Mask 3 when a pending timer reload/MSB sample needs its
  next four-clock aperture, even with TAC disabled.

OR-ing the current DIV with the appropriate mask gives
the last quiet coordinate; the next increment is live.
The bounded 16-bit subtraction also retains correct wrap
semantics. No separate HALT timer or speculation about
how many TIMA increments remain before overflow is needed.
Similarly, the serial latch is bounded even when the
serial transfer is inactive: the period is 256 CPU clocks
in the normal case, or eight with native CGB fast serial
selected.

The PPU bound is a distinct certificate, not a request
to skip rendering. In settled scan/blank intervals
`ppu_halt_quiet_dots()` returns the remaining outer raster
span. Physical DMG does not admit drawing through this
HALT shortcut. CGB can additionally admit a conservative
prefix of Mode 3 with no pending window shift/write aperture
and no stop-mode-3 state. It takes half of the smaller
remaining distance to X=157 or H=166, clamped to the
outer raster span. That permits even a worst-case
two-position retirement in one dot while staying before
the possible terminal STAT, H-position decode and HDMA request
apertures. For example, with X=100 and H=108 and
at least 28 certified raster dots remaining, this bound
is `min(157-100,166-108)/2 = 28` dots. It makes no
assumption that a tile fetch is quiet or that a pixel
cannot stall.

#### Worked example: an enabled timer overflow during HALT

Consider an illustrative already-settled HALT state with
normal CPU speed, timer IE enabled, no pending enabled IF
requests, TAC enabled on bit 3 (16-T period), TIMA=$FF
with the prior high MSB already sampled, and no active
DMA or link. Fix the opening divider phase at $1202.
Assume 96 dots remain before the input/frame boundary
and at least 48 HALT-safe PPU dots remain.

The timer deadline is `$1202 | $000F = $120F`.
The next serial latch is at $1300, so its quiet bound is
253 T-clocks. With the frame bound of 95 dots and PPU
bound of 48 dots, the timer is the limiting source:
`$120F - $1202 = 13` clocks. Rounded down to complete
M-cycles, the HALT window admits **12 T-clocks**.

| Elapsed CPU T-clocks | DIV after tick | Event |
| ---: | --- | --- |
| 0 | $1202 | Settled HALT; enabled request pins are zero. |
| 4, 8, 12 | $1206, $120A, $120E | Closing boundaries of three M-cycles whose wake samples (at their original T3 or T4 apertures) can be omitted. |
| 13 | $120F | Last certified timer coordinate. |
| 14 | $1210 | TAC falling edge increments TIMA from $FF to $00; the next reload sample becomes pending. |
| 15 / 16 | $1211 / $1212 | CGB normal T3 / DMG T4 wake sample finds no request yet; the fourth M-cycle completes. |
| 17 | $1213 | Last coordinate before the pending reload sample. |
| 18 | $1214 | Timer samples the falling TIMA MSB, reloads TMA and raises IF during the timer phase. |
| 19 / 20 | $1215 / $1216 | CGB normal T3 / DMG T4 wake sample sees the pending enabled request; the fifth M-cycle completes and HALT is left. |

Only the first three M-cycles were batched. At their
endpoint the next timer bound is one T-clock, so it
cannot admit another whole M-cycle. Following the overflow,
the reload-pending mask tightens the deadline further.
The existing timer and CPU paths perform the two live
M-cycles. They retain both the IF assertion at elapsed T18
and the CPU's own subsequent sample; no interrupt is
injected by the HALT optimizer.

A request becoming pending at T18 is not a request to
resume the CPU at T18. Likewise the earlier TIMA wrap
at T14 is not a wake-up event. If the PPU, rather than the
timer, had raised IF after the CGB T3 sample of the last
M-cycle, the next M-cycle would still have to observe it.

With native CGB double speed, the same 12 CPU-clock
prefix corresponds to six PPU/APU dots and twelve master
periods. The timer/serial limits are already CPU-clock
distances and are not doubled. The dot-based limits are
converted, then the result is rounded down to a four-CPU-
clock boundary. CGB fast serial could shorten this same
example further: from $1202, its eight-clock latch period
permits only five quiet CPU clocks before $1208, hence a
four-clock batch. The next live wake sample uses the
double-speed T4 aperture rather than the normal-speed T3
one.

#### A wider CPU window is not a hardware shortcut

After admitting the span, `cpu_try_halt_quiet()` simply
calls `core_advance_cpu_clocks(uint8_t(span))` and returns
to the core loop. That is the same scheduler used for
ordinary instruction clocks. Each peripheral may apply
its own independent optimizations; any necessary PPU
fetch/shift, APU oscillator/filter, mapper time accounting
or other local work still occurs. On returning, the next
CPU tick reevaluates the certificates from their current
state and uses the ordinary wake path if batching is no
longer possible.

This is why the HALT optimization can save much more
than just a repeated test of IF: it removes repeated
CPU-loop entry and four-clock dispatch, giving the
peripheral scheduler larger uninterrupted windows in
which its own phase-preserving optimizations can operate.
It never reanchors the guest clock, skips an IRQ aperture
that could produce a different result, or treats a
hardware HALT as a host thread sleep.

Relevant implementation: `cpu_try_halt_quiet()`,
`cpu_sample_halt_wake()`, `cpu_halt()` and `cpu_tick()`
in `src/cpu.cpp`; `ppu_halt_quiet_dots()` in
`src/ppu.cpp`; `timer_rearm_deadline()` in `src/timer.cpp`;
and the ordinary clock-position and peripheral-window
machinery in `src/clock_phase.h`, `src/peripheral_clock.h`
and `src/cgb_peripheral_clock.h`.

STOP is handled through the actual hardware clock gates. Native
CGB KEY1 speed switching has a settling stage, a dedicated divider
reset and a CPU hold; it is not equivalent to executing the next
instruction at twice the speed immediately. Host waiting in the
frame pacer or during a network stall is different again: waiting
does not by itself advance any guest oscillator counters.

## 4. Physical hardware and clock domains

Physical revision is fixed for the loaded ROM. The model enumerations
group DMG-0/A/B/C and CGB-0/A/B/C/D/E so the common hardware-family
predicate is cheap. DMG-B and CGB-C are defaults. Model-specific
boot state is reconstructed at cartridge entry; the emulator does
not execute a substituted test-oriented boot ROM as part of normal
startup. Physical revision and the cartridge's CGB operating mode
are separate.

MGB (Game Boy Pocket) is appended after SGB2: the on-disk model IDs
0–10 and existing request values remain unchanged, and MGB uses model
ID 11. It is not inside the contiguous CGB range. Explicit selection
uses the shared later-DMG reset projection (divider, PPU raster, APU,
serial, RAM) with accumulator `0xFF` rather than `0x01`; F still
depends on the header checksum. Pan Docs' [Power-Up Sequence](https://gbdev.io/pandocs/Power_Up_Sequence.html)
and the MGB-labelled Mooneye acceptance tests constrain the handoff.
The [Game Boy Complete Technical Reference](https://gekkio.fi/files/gb-docs/gbctr.pdf)
documents the shared DMG/MGB oscillator frequency. Untouched SRAM uses
the existing deterministic seed, and no new hardware timing claims
are made for the DMG-C-specific OAM/palette observations.

MGB enters the physical monochrome scheduling path at 4,194,304 Hz;
no new clock, divider, quiet-window admission, serial endpoint,
RTC policy or payload field is added. Same-model save states and
rewind reuse the existing codec; the disk model ID prevents cross-model
loads. Native CGB-only features remain unavailable. Automatic ROM
selection is unchanged, and the host grayscale palette is optional.

| Clock coordinate | Physical DMG | CGB normal speed | CGB double speed |
| --- | ---: | ---: | ---: |
| Master oscillator coordinate | T-clock domain | 8,388,608 Hz | 8,388,608 Hz |
| CPU / DIV clock (when enabled) | 4,194,304 Hz | 4,194,304 Hz | 8,388,608 Hz |
| PPU / base APU dot clock | 4,194,304 Hz | 4,194,304 Hz | 4,194,304 Hz |
| Guest frame accounting | 70,224 T-clocks | 70,224 dots | 70,224 dots |

[`cgb_clock.h`](src/cgb_clock.h) keeps independent master, CPU-edge
and dot-edge coordinates, dot phase and the clock-selection/hold
state. DIV remains a resettable hardware register/counter; it is
not the monotonically advancing master oscillator coordinate.
At double speed two CPU clocks correspond to one LCD dot. A frame
continues to represent 140,448 CGB master periods. APU waveform
timing remains tied to its base domain, with CGB divider-derived
events and CPU-clock-dependent read/write apertures preserved.

### Three specialized execution paths

- **Physical DMG:** The original shared T-clock scheduler in
  `peripheral_clock.h` invokes the DMG peripheral paths. No CGB
  master-period loop is inserted into the DMG scheduler.
- **Native CGB:** The CGB scheduler handles this separate CPU/dot
  coordinate system, CPU holds, both speed modes, CGB IRQ and DMA
  interactions, RGB555 output and native-only hardware.
- **CGB compatibility:** The CGB scheduler and PPU are specialized
  for monochrome operation on Color hardware. Locked KEY1 means
  normal speed and an aligned dot phase; native-only fast serial
  and VRAM DMA paths are absent from this specialization, and
  native-only register access remains restricted. The physical
  CGB timer, LCD, APU, IRQ and OAM-DMA behavior remains. Its renderer
  uses monochrome palette/priority rules with the compatibility
  RGB555 palettes supplied by the reconstructed boot state.

Templates select native and compatibility paths at the scheduler
boundary (and normal versus double-speed aligned CGB windows).
The hot loops need not repeatedly decide whether an unavailable
native feature is enabled. Shared implementation is retained where
the hardware actually shares the same semantics, without making
compatibility mode behave as a DMG CPU revision.

## 5. Quiet intervals and fast paths

GoodBoy's quiet intervals are **local bounded safety certificates**.
They are not a second approximate hardware model, nor do they
require the whole machine to be idle. If a hardware signal is
known to remain settled until a specific coordinate, reevaluating
that signal on every clock is unnecessary. Other domains can be
active during the very same interval.

A certificate is valid only in the clock domain and state for which
it was established. Writes, latch changes, selected divider edges,
mode transitions, FIFO refills or a new observer can shorten it,
invalidate it or require fallback. Quiet spans stop before an event
which must be executed in detail.

The typical sequence is:

1. CPU offers a window with no internal observation.
2. The scheduler checks whether skipping repeated cross-domain
   work can be safe: no live DMA ownership/start/release, required
   serial edge, pending link event or relevant timer transition.
3. Each local domain admits its own span or reports an eligible
   prefix.
4. Accumulate the corresponding counters, retain settled state and
   evaluate genuinely active work at its original boundaries.
5. Execute the remainder in an appropriate specialized or scalar
   path; account for the original elapsed clocks exactly once.

### Establishing and invalidating a certificate

A certificate is established by its **hardware owner**, usually while
executing the detailed path at a known sampling edge. That is the
point at which it knows the current latches, inputs and pending
events are consistent. The scheduler/consumer checks this recorded
evidence cheaply rather than recomputing it on every clock. There is
no global "everything is quiet" flag.

Two reusable primitives in [`clock_phase.h`](src/clock_phase.h) express
different lifetimes:

| Certificate | Meaning | Expiry or invalidation |
| --- | --- | --- |
| `clock_quiet_interval<Clock>` | Every coordinate in the local half-open interval up to an exclusive endpoint is certified. `covers(now, count)` checks that the entire proposed span fits. | Reaching the endpoint, a changed assumption, or a reset/wrap of the coordinate. The owner calls `invalidate()` before reset/wrap; zero disarms it. |
| `clock_quiet_input<Key>` | A nonzero captured input key qualifies a settled control state. | Input changes or another wake source invalidate the key. Using `armed()` rather than comparing the key is safe only when every relevant input change explicitly revokes it. |

Specialized domains can also use simpler representations, such as a
retained divider endpoint or a bounded count of safe dots. None of
these primitives moves a clock by itself. Each domain must still
advance its own counter, retain its phase and perform any work that
was not certified as redundant.

**Timer: derive the endpoint from the actual divider.**
`timer_rearm_deadline()` in [`timer.cpp`](src/timer.cpp) considers the
pending TIMA reload sample and the currently selected TAC input, as
well as the next visible DIV-byte boundary. These boundaries are
power-of-two subdivisions of the same binary counter. The last
safe coordinate is represented as

```cpp
timer_quiet_through = timer_internal_sysclk | mask;
```

Here the timer's endpoint is **inclusive**, unlike the general
half-open primitive. With a pending reload sample the mask is 3
(the last coordinate before an M-clock boundary); otherwise it is
chosen from the TAC-dependent masks. A window of `n` clocks is
accepted only if `n <= uint16_t(through - divider)`. It advances
the live divider by `n` without executing a redundant timer
evaluation. The next excluded edge is handled by the detailed
timer tick, which can update TIMA, visible DIV, the APU divider
input or interrupt latches and establish a new endpoint. DIV/TAC
writes and relevant TIMA changes recompute the deadline. The serial
divider supplies another bound even if no transfer is in progress:
its physical clock latch still has edges.

**PPU: certify settled control, then separately certify drawing.**
The outer `ppu_quiet_span` is armed after the actual HCLK sampling
edge, when the raw LCD mode and bus gates, coincidence source and
STAT input agree with their settled state. Pending mode/coincidence
events, window shifts or palette transitions can prevent admission.
The interval ends before the relevant scan/line/startup boundary.
In mode 2, the quiet scan implementation still performs its OAM
samples; in mode 3, a quiet control interval is not by itself a
certificate that all drawing can be fused. The outer certificate now
distinguishes scan, blank and drawing spans. On interior VBlank lines
LY 145–152, blank admission can begin from dot 8 once the vertical
clock and HCLK/bus/STAT inputs have settled. No pixel or sprite fetch
is needed there. VBlank entry, the final LY 153/0 line, HBlank and line
tails retain their existing bounds. Register writes and pending events
still revoke admission; the scheduler, IRQ and RTC dispatch are unchanged.

The inner `ppu_bg_quiet_span` is established by
`ppu_try_arm_bg_quiet()`. For horizontal coordinate `h`, the end
is the next potentially relevant sprite X or earlier window
comparison (including an active window's second WX comparison).
A pending scroll discard, sprite fetch, window selection/refill
or nonempty visible OBJ payload can prevent admission. The fused
drawing entry additionally checks both certificates, pixel/raster
limits and the ability of the fetcher/FIFO to supply the entire
span: refills that fit the proven fetch timing are executed, not
omitted. A changed WX/WY, LCDC, LYC, STAT or palette value, for
example, invalidates the outer span at the register-write handler
and leaves the normal sampler to observe the new value. The next
outer certificate clears the old inner certificate before
re-establishing the drawing proof. The code also avoids repeatedly
scanning the sprite queue across short gaps: it retains a next-probe
coordinate instead of retrying at every intervening pixel.

**APU: qualify the control state and count safe local progress.**
After executing the control-transition path, the APU can arm
`apu_control_quiet` with its divider key if sweep, restart,
trigger and wave-control latches no longer need service.
`apu_certify_raw_quiet()` also limits the raw-sample certificate
by the next resampler output-bin boundary and audible square
frequency edges. Local wave and noise terminal counts further
limit the safe dot prefix. A write to an APU register, an external
APU observation or a divider transition must be handled at its
actual aperture. On CGB double speed, consumed quiet credit is
materialized **before** the edge/read/write is handled. Writes
invalidate the raw-sample and control certificates and, where
applicable, the mixer cache. A read flushes deferred progress so
it can see the right channel state without claiming that time
has advanced beyond the read.

An invalidated certificate means only that the old proof is no
longer sufficient. It does not roll back elapsed time or force
every unrelated peripheral onto a detailed path. The next window
can receive a fresh certificate after the owner has processed the
change, while other still-valid domains may remain eligible.

### DMG admission

`clock_peripheral_window` combines serial quiet, complete DMA idle
(including delayed events) and BGB link admission before attempting
the timer window. The PPU may then accept the interval and the APU
may accept a shorter prefix. If the PPU fails admission, the necessary
PPU/APU work still runs while a settled divider can be advanced in
bulk. If the initial cross-domain checks fail, the normal ordered
peripheral tick remains available. This ensures active transfers and
phase-sensitive observations are not silently omitted.

### CGB admission and accounting

`cgb_cpu_window_quiet` excludes unsafe CPU-domain events such as DMA,
IRQ ACK release, speed transitions and an active transport. It
combines independent wake-source checks and uses the intersection of
the timer and serial quiet endpoints. The aligned path specializes
one or two CPU clocks per dot, avoiding reconstruction of the
master/CPU/dot mapping on every local observation.

An admitted PPU span can run using its own timing certificate;
the APU can separately accept a prefix. Where the PPU has already
retired the whole span (and cannot request HDMA inside it), native
CGB handles only the remaining APU tail without redispatching the
PPU. Live dots retain their original CPU, DIV and master coordinates.
The unaligned path reconstructs those coordinates explicitly; it
does not round time to an aligned dot boundary. The scalar path
handles edge/observation cases outside the certificates.

The frame clock is accounted at the completed CPU window or phased
tick boundary. Both aligned and unaligned paths return the number
of dots actually elapsed, independent of CPU speed.

### Worked example: advancing independent domains on CGB

Consider an illustrative native CGB double-speed window of eight
CPU T-clocks with no internal CPU observation. This is a worked
application of the production scheduler's rules, not a captured
trace or a claim that every eight-clock window has these conditions.
Assume the opening dot phase is zero, the master coordinate is
10,000, the CPU-edge coordinate is 8,000 and the dot coordinate is
5,000. The current DIV is `1204` (hex).

1. **CPU-domain admission.** Suppose TAC selects the fastest enabled
   timer tap with no pending reload sample. The timer mask is
   `0F`, so its inclusive quiet endpoint is `120F`. Normal serial
   mode has a 256-CPU-clock divider-latch period, giving serial
   endpoint `12FF`. `cgb_cpu_window_quiet` intersects them:
   `120F & 12FF = 120F`, leaving 11 quiet CPU clocks. Eight fits.
   Assume DMA, pending IRQ acknowledgement, speed switching and
   the network transport are also inactive/settled as required
   by the admission predicate. No shared CPU-domain event may be
   skipped within this window.
2. **Convert the window, not the hardware.** Double speed consumes
   one master period per CPU T-clock and two master periods per
   LCD dot. Eight CPU clocks therefore contain four dots.
   `cgb_advance_aligned_quiet_window<true>` is entered with
   `dots = 4` and `cpu_per_dot = 2`.
3. **Independent PPU progress.** Assume both PPU certificates and
   all other fused-drawing conditions cover these four dots.
   For example, the drawing certificate may end at horizontal
   coordinate 48 while the next four horizontal positions are
   40–43. The PPU can execute one fixed-size four-dot fused
   chunk, preserving fetcher, shifter, palette and output latch
   behavior at the original local apertures. The fused routine
   temporarily advances its fetcher-facing master time for
   those apertures and restores the shared master coordinate
   before returning. It cannot cover the HDMA request aperture.
   All four PPU dots are now logically completed; the scheduler
   has not yet retired all four shared dot coordinates.
4. **Independent APU prefix.** Assume only two more dots of
   double-speed APU quiet credit remain, with nothing previously
   consumed but unmaterialized. `apu_cgb_double_quiet_prefix(4)`
   returns 2, consuming that credit and recording two elapsed
   local dots. The packed credit uses its low byte for remaining
   dots and high byte for consumed, not-yet-materialized dots:
   `0002 + 2 * 00FF = 0200` (hex). It need not immediately
   mutate every oscillator counter. The remaining two dots are the APU tail; the PPU
   does not need to be invoked again.
5. **Account and finish the tail.** The scheduler advances the
   shared master, CPU-edge, dot and DIV coordinates arithmetically
   through the two-dot quiet prefix. Before each subsequent APU
   tail call, it advances the same coordinates by one dot. At
   dot three, `apu_cgb_double_clock_live()` materializes the
   already consumed two dots against the old state and executes
   the ordinary APU dot at its correct coordinate. The remaining
   dot is also visited; that call may use newly armed credit if
   it is safe. Completion is reported to the caller as four dots,
   and frame accounting charges four, not eight.

The table shows the *logical guest timeline*, independent of the
C++ order in which the admitted work was evaluated:

| Boundary | Master periods | CPU edges | LCD/APU dots | DIV (hex) | APU work |
| --- | ---: | ---: | ---: | ---: | --- |
| Opening | 10000 | 8000 | 5000 | 1204 | Two safe local dots remain |
| Dot 1 | 10002 | 8002 | 5001 | 1206 | Consume quiet credit |
| Dot 2 | 10004 | 8004 | 5002 | 1208 | Consume quiet credit |
| Dot 3 | 10006 | 8006 | 5003 | 120A | Materialize prefix; execute live dot |
| Dot 4 | 10008 | 8008 | 5004 | 120C | Visit APU tail; possibly new credit |

```text
Logical dot index           1       2       3       4
CPU / master edges       1--2    3--4    5--6    7--8
Timer / DIV              +2      +2      +2      +2
PPU                      [----- fused four-dot work -----]
APU                      [ quiet prefix ] [ per-dot tail ]
Shared dot accounting    +1      +1      +1      +1

Host execution order:    PPU span -> APU prefix credit -> bulk
                         coordinate update -> APU tail visits
```

It is safe for these **host operations** to run in a different
order only because admission excludes cross-domain observations
inside the compressed portions. The CPU cannot read the PPU
early, the PPU cannot start a transfer that samples APU state
inside the admitted drawing span, and the APU cannot see a
new DIV input within the certified CPU-domain interval. If
any of those dependencies becomes possible, the scheduler
must decline that optimization. It is not equivalent to
letting separate devices run freely to unrelated times.

For instance, had native fast serial been selected instead,
its divider-latch period would be 8 CPU clocks, giving end
`1207`; only three CPU clocks would be quiet. The same eight-clock
proposal would fail the CPU-domain admission and run via the
ordered scalar path. Similarly, a pending timer reload sample
at the opening coordinate gives mask 3/end `1207`. A changed
WX or palette input could instead invalidate **only the PPU**
certificate, and a live APU write could shorten or revoke the APU
prefix, without implying an extra guest clock or a different
frame length.

#### Unaligned windows retain the half-dot phase

Native CGB cannot assume every CPU window starts on a dot edge.
The general unaligned path saves the opening master, CPU, dot
and divider coordinates and computes where each actual dot edge
falls. For opening half-dot phase `p` (0 or 1) and master-period
count `M`, the number of dots is `(p + M) / 2`, using integer
division, and the final half-dot phase is `(p + M) & 1`.
Dot number `i` (one-based) occurs at master offset `2*i - p`.

For example, four double-speed CPU clocks beginning at phase 1
retire two dots at offsets 1 and 3, not offsets 2 and 4:

| Master offset | CPU clocks elapsed | Dots elapsed | Dot phase |
| ---: | ---: | ---: | ---: |
| 0 | 0 | 0 | 1 |
| 1 | 1 | 1 | 0 |
| 3 | 3 | 2 | 0 |
| 4 (window end) | 4 | 2 | 1 |

The unaligned scheduler reconstructs each live dot's absolute
master coordinate and corresponding CPU/DIV position; it then
restores the full endpoint, including the leftover half-dot.
At normal speed there are two master periods per CPU clock,
so CPU offset within that general calculation is obtained
by dividing the master offset by two. An intermediate dot
may precede the closing CPU edge. This is why merely ticking
the PPU and APU for the right *number* of dots, after
advancing the CPU divider to the window's end, would not
preserve the hardware phase relationships.

The aligned and unaligned cases together illustrate the central
invariant: the optimized path may reduce evaluations or defer
materialization, but it must produce the same state and
observations at the same **logical** coordinates as the detailed
path.

### Why checking the certificate matters

An expensive admission test executed constantly can cost more than
the work it avoids. GoodBoy uses cached evidence, combined tests,
bounded spans, fixed-size common cases and delayed re-probing rather
than rescanning every candidate on every pixel. A failed admission
should leave enough information to choose the correct fallback, not
force the hot path to redo the same test repeatedly.

The objective is to optimize representative games while retaining
the full timing behavior at the boundaries that tests deliberately
stress.

### Runtime diagnostic instrumentation

PPU and APU diagnostic windows are independent and may be open together.
The UI owns the shared GPU device and diagnostic viewports (or the
separate compatibility renderers); the worker produces diagnostic
snapshots through the presentation mailboxes. Visibility requests are
synchronized at scheduler boundaries, including while paused. Opening
a viewer invalidates the relevant quiet-path certificates or materializes
already-accounted work and enables detailed capture. It does not add
guest clocks. Only the paths that would skip required diagnostic samples
or transitions are suspended. Closing the viewer removes the capture
requirement, allowing normal quiet-path admission to re-establish itself
from the actual hardware state. No compile-time PPU/APU rendering switch
is needed; `CORE_PPU_PIXEL_TRACE` is a separate compile-time pixel trace.

The PPU capture records the BG map, VRAM tile atlas, FIFO final-source
view, internal PPU mode, STAT IRQ transitions and scroll-register history
per dot. Native CGB map colors use the game's tile attributes and palette
RAM; the raw VRAM atlas selects representative palettes for referenced
tiles (a tile can be used with several palettes) and can display bank 0
or 1. Window pixels retain a blue source indication and final OBJ pixels
have a contrasting highlight so the winning sprite remains distinguishable
from BG even in a full-color frame. These colors are diagnostic
presentation only, not modifications to the game framebuffer.

The APU capture records raw channel waveforms and status alongside
filtered native-rate stereo PCM. Channel monitor mutes are independent
of capture visibility: they alter the host-facing analog mix, not guest
channel enable, counters, envelope timing or CGB PCM registers. Before
changing the mask, the worker flushes already elapsed quiet work using
the previous mix and revokes raw-sample credit. The mask participates
in subsequent mixer-cache decisions. Closing the window clears the monitor
mute mask and removes the waveform capture requirement, so a hidden
viewer cannot leave channels inaudible. The worker settles the old mix
before applying the reset; normal quiet-path admission then resumes.

## 6. PPU: the fetcher, shifter and pixel latches

The PPU is a pipeline rather than a whole-scanline renderer.
OAM search, fetcher map/attribute/bitplane reads, BG and OBJ
queues, sprite selection, window comparisons, shifter position,
palette sample and final LCD output each have their own state and
observation apertures. Mode lengths can vary with live rendering
behavior and writes.

A quiet control interval can omit repeated settled mode/bus checks
without skipping the OAM samples or pixels that still need to occur.
Mode 3 also admits certified BG/window-only fused spans. A certificate
is constrained by the next candidate sprite X, window equality
(including the second comparison), pending window/refill/scroll
state and relevant register/mode apertures. The retained sprite
queue must not contain visible OBJ data. Short gaps are normally
cheaper to handle through the general path than to certify again.

The fused path still executes tile fetch/refill and shifter work;
it does not draw an approximate version of the line. The compact
ring FIFO retains color/palette data, and a chunk can cross an
eligible refill while maintaining the physical fetch phase.
Already-retired pixels are resolved directly when their inputs
are certified; the necessary trailing output latches are rebuilt
for the next ordinary dot.

Physical DMG has its own fused drawing implementation. CGB
compatibility and native CGB share a templated CGB-specific
refill-aware implementation, with specialized pixel resolution.
Compatibility uses a cached combined monochrome shade and RGB555
lookup; native CGB retains tile attributes, actual palette entries
and priority semantics, including pending OBJ payloads at the
output apertures. Native common two- and four-dot chunks have
fixed-size specializations. Fused drawing stops before apertures
such as the native CGB HDMA request at the end of drawing.

### What makes a refill safe to fuse?

A BG FIFO refill is not necessarily a pause in drawing. The
fetcher and shifter normally overlap: the shifter consumes
the pixels of one tile while the fetcher obtains the next
tile's index and two bitplanes. Once the next row is complete,
the fetcher can hold it until the FIFO is empty. The next dot
then inserts eight pixels and can retire the first of them
on that same dot.

The fused path exploits this relationship rather than requiring
the entire proposed interval to be free of FIFO refills.

The relevant fetcher phases, numbered **before** the dot on
which they execute, are:

| Phase | BG fetcher operation |
| ---: | --- |
| 0 | Establish the next tile-map address. |
| 1 | Capture the tile index (and attributes in native CGB mode). |
| 2 | Advance the fetch phase without a data capture. |
| 3 | Sample the tile-data address and read the low bitplane. |
| 4 | Sample the high-plane address/selection; preserve the CGB-specific selection aperture. |
| 5 | Capture the high bitplane and push the completed row if permitted. |
| 6 (held) | The completed row waits until the FIFO can accept it. |

The ordinary path contains additional behaviors for sprite
interference, window startup/refill and register-write
apertures. The fused BG certificate specifically excludes
such interference. The table therefore describes the
uninterrupted fetch/shift sequence, not every possible Mode 3
transition.

Given a certified drawing span, let:

- `n` be the requested number of PPU dots.
- `q` be the current BG FIFO occupancy.
- `f` be the current fetcher phase.

If `q >= n`, the FIFO already contains enough pixels for
the span. The fetcher must still perform any remaining live
map and plane operations; it cannot push another row while
the queue remains nonempty.

If `q < n`, the first empty FIFO dot will arrive after
`q` pixels have retired. The admission check is:

```cpp
if (initial < clocks &&
    unsigned(ppu_fetcher_internal_clock) + initial < 5)
    return false;
```

This is the actual refill readiness condition in
`ppu_try_advance_cgb_fused_drawing()`. Phase 5 can complete
and insert the row on the first empty dot; phase 6 already
has a completed row waiting. If the sum is below 5, a
fetch-induced shifter stall is possible and the continuous
fused drawing path must decline. The normal PPU machinery can
still execute that interval, including the stall.

For physical DMG, the equivalent admission also excludes the
special blank insertion detected by
`ppu_fetcher_blank_at()`. An ordinary completed tile refill
and a window-related blank insertion are not interchangeable.

### Worked refill: four dots, two old pixels, one new tile

Consider a certified, aligned four-dot native CGB drawing
window. The following coordinates are illustrative, not a
captured hardware trace.

At the opening of the interval:

- The master clock is at 10000 (two master periods per PPU dot).
- Horizontal position H is 40, and shifter X is 32.
- The BG FIFO has two pixels left: A0 and A1.
- The cursor is 14 in the 16-entry ring, so those pixels
  occupy slots 14 and 15.
- The fetcher is at phase 3 of fetching the next tile B:
  the map data has been obtained but the two bitplane
  captures have not yet completed.

The refill admission condition succeeds: `3 + 2 = 5`.
The scheduler therefore knows that it can retire a pixel
on each of the next four dots without eliminating the
fetcher's intermediate operations.

| Dot | Master coordinate | Fetcher operation | Shifter retirement | Fetcher phase after | FIFO occupancy after | Cursor after |
| ---: | ---: | --- | --- | ---: | ---: | ---: |
| 1 | 10002 | Phase 3: capture B's low bitplane | A0 | 4 | 1 | 15 |
| 2 | 10004 | Phase 4: sample B's high-plane address | A1 | 5 | 0 | 0 |
| 3 | 10006 | Phase 5: capture B's high bitplane, insert B0–B7 | B0 | 0 | 7 | 1 |
| 4 | 10008 | Phase 0: establish the following tile's map address | B1 | 1 | 6 | 2 |

Notice that FIFO occupancy is zero **between** dots 2 and
3. There is nevertheless no shifter stall: the fetcher
supplies B0 before the shifter retires a pixel on dot 3.
Drawing four pixels does not mean drawing from a FIFO which
was nonempty at every opening boundary.

The CGB implementation divides this chunk into three
transport segments:

1. **Nonempty prefix** (two dots). In
   `ppu_advance_cgb_nonempty()`, the fetcher sees the
   original master coordinates and the original pre-retirement
   H/X positions. Only live fetch phases need to be executed;
   a phase-2 idle step just advances the phase, and a phase-6
   hold needs no further fetch work. At the end of the
   prefix the cursor, occupancy and H/X are transported to
   the corresponding endpoint.
2. **Refill dot** (one dot). The local master clock reaches
   10006. The normal `ppu_fetcher_step_bg()` executes the
   phase-5 capture and performs the usual eight-pixel push,
   including the original tile/attribute and fetch-address
   bookkeeping. H/X are then incremented, occupancy reduced
   from eight to seven, and the cursor advanced from zero
   to one. The refill dot is not an extra elapsed dot.
3. **Nonempty suffix** (one dot). The following map setup
   sees master coordinate 10008 and H=43, X=35, after the
   first B pixel has retired. It therefore sees the original
   phase relationship between fetcher and shifter.

The result is master coordinate 10008, H=44, X=36, fetch
phase 1, FIFO occupancy 6, and cursor 2 — precisely the
endpoint of the ordinary four-dot execution for these
inputs. Fetch phases are not derived from the number of
pixels drawn: the fetcher state travels independently and
is synchronized at its own apertures.

If the opening phase had instead been 2, the sum would
have been 4. On the first empty dot the fetcher would still
be sampling the high-plane address, with the high data
capture a dot away. The exact same four-dot request must
then be rejected as a continuously shifting fused span.
The scheduler must not advance the shifter by four
pixels just because four oscillator dots elapsed.

### Why keep a 16-slot ring and two output latches?

The ring also makes it possible to fuse the LCD output work
without copying both the old and new tile into a temporary
pixel array. In the example above the old two pixels
occupy slots 14–15. Refill writes eight pixels into slots
0–7. The physical storage of the two retired old pixels
remains intact even though they are no longer logically
in the FIFO.

```text
Slot:   0  1  2  3  4  5  6  7  8 ... 13 14 15
Data:  B0 B1 B2 B3 B4 B5 B6 B7  - ...  - A0 A1
              ^
              cursor after four dots

Live FIFO:      B2 B3 B4 B5 B6 B7
Retired pixels: A0 A1 B0 B1     (logical order)
```

The dashes denote irrelevant slots; retired entries need
not be zeroed solely because they are no longer live.
The complete four-pixel retirement sequence is still
accessible as `fifo[(opening_cursor + i) & 15]`. Since a
CGB fused chunk is at most eight dots and can contain at
most one eight-pixel refill, the refill cannot overwrite
the old entries needed by that chunk. Longer CGB spans
are split into chunks of two to eight dots (avoiding a
one-dot tail). Native CGB has dedicated fixed-size
common two- and four-dot cases as well.

There is a second important distinction: **retirement from
the FIFO is not the final LCD palette/output aperture.**
Two pending LCD payloads survive across the entrance and
exit of the optimized span.

Suppose the opening palette sample contains pixel P, and
the opening output latch contains the subsequent pixel Q.
With the four retirements above, the LCD pipeline evolves
as follows:

| Dot | Resolved LCD pixel | Palette sample after dot | Output latch after dot |
| ---: | --- | --- | --- |
| Opening | — | P | Q |
| 1 | P | Q | A0 |
| 2 | Q | A0 | A1 |
| 3 | A0 | A1 | B0 |
| 4 | A1 | B0 | B1 |

A fused chunk can resolve the two opening payloads through
the ordinary mixer logic, and resolve the interior pixels
directly because the absence of an intervening palette or
control write has been certified. It reconstructs the
two trailing payloads, B0 and B1, in their original
`lcd_palette_sample` and `ppu_output_latch` stages.
Their screen indices, color, palette and applicable
control signals are retained. The next detailed dot can
therefore observe the normal pipeline state, including
the effect of a subsequent register write on the appropriate
sample aperture.

In native CGB mode this also means the optimized interior
pixels retain their per-tile palette selection and color;
the two opening payloads can contain OBJ data which must
still be processed by the normal native mixer. Compatibility
mode uses its specialized shade/RGB555 cache instead.
Physical DMG uses its own two- and four-dot templates, with
the same principle of preserving the two output stages
but DMG-specific fetch address and palette semantics.

### Returning from the fused path to the scheduler

The local CGB transport projects the master coordinate onto
the real fetch apertures, rather than evaluating all the
fetches at the endpoint of the interval. The native path
also accounts for the opening half-dot phase: a nonzero
opening phase means the first dot is one master period away,
not two. On return it restores the caller's master coordinate
and dot phase; the enclosing scheduler accounts for the
shared elapsed time once. The PPU advances its local total
dot and raster counters by the executed span.

The same admission boundaries still apply to sprites,
window comparisons, pending writes and end-of-drawing
events. No CPU, DMA or other conflicting observer may be
silently passed over merely because the FIFO can refill.
The certificate is what allows intermediate state to be
transported locally instead of materializing it globally
on each dot.

This is why the fused renderer is neither a scanline
approximation nor a shortcut that prefetches tile data.
It combines a bounded sequence of already-proven operations,
performs the remaining live fetches at their actual phases,
and retains the state needed to return to the detailed
pipeline at the next boundary. It removes repetitive
dispatch, bookkeeping and pixel-pipeline work rather than
removing the hardware's time or its observable behavior.

Relevant implementation in `src/ppu.cpp`:
`ppu_fetcher_step_bg()`, `ppu_fetcher_push_bg_row()`,
`ppu_fetcher_advance_bg_nonempty()`,
`ppu_advance_fused_drawing()`,
`ppu_advance_cgb_nonempty()`,
`ppu_advance_cgb_fused_chunk()` and
`ppu_try_advance_cgb_fused_drawing()`.

## 7. APU: waveform production, local clocks and host audio

The APU models pulse duty/frequency and sweep, wave RAM/channel
timing, noise LFSR, envelope and length units, frame sequencer,
DAC and mixer state. CGB adds revision-specific timing and PCM
readback; these are not derived from the host sample stream.
A CPU register write can invalidate cached local control state or
force materialization of deferred oscillator progress before it
is observed.

### Separate the guest clocks from the audio output rate

The APU has its own local oscillator phase, period counters,
divider sampling apertures and four-dot raw-sample clock.
The internal raw-sample rate is 4,194,304 / 4 = 1,048,576 Hz.
The normal output is 48,000 Hz stereo. A raw sample is a
digital-channel/DAC/mixer observation at the original guest
coordinate; it is not an output PCM sample.

The following optimizations operate at different boundaries:

- **Control quiet:** trigger propagation, length/envelope/frame
  sequencer and sweep logic need not be reevaluated while
  their sampled inputs and retained latch state are settled.
- **Oscillator quiet:** transport local counters and phases
  arithmetically up to the next live edge, or reconstruct
  deferred channel state before an observation.
- **Raw-sample quiet:** a known constant mixer input lets the
  resampler advance its coordinate without evaluating each
  four-dot sample.
- **Analytical high-pass filter (HPF):** integrate the changing
  capacitor state and the actual filtered values over a
  constant-input run, without a per-raw-sample recurrence.

These are separate proofs, not a single test for silence.
An audible constant waveform segment is just as eligible
for the analytical filter as a constant zero input. Conversely,
a silent channel can still have running oscillator state which
matters when the CPU next writes to or observes it.

### Establishing and revoking the quiet intervals

The control certificate (`apu_control_quiet`) is armed after
the ordinary control path has processed the trigger and period
latches. It requires the sweep clock to be settled, no
pending start/write/restart propagation, the wave trigger
control to be settled, and the sampled divider level to
agree with the current input. The modulo-eight local APU
phase keeps advancing even when those control checks sleep.

The individual oscillators retain their own boundaries:

- CH1/CH2 retain the period, duty position and PWM latch.
  The square clock checkpoint records the last materialized
  raw-sample and sub-sample coordinates. The elapsed period
  counts are reconstructed before a control change, a CPU
  write or a required raw sample. A silent square can even
  cross multiple reload edges using quotient/remainder
  arithmetic while retaining its final duty phase.
- CH3 may transport only its frequency countdown when its
  SRAM fetch, access, CPU port and restart state are settled.
  The terminal counter edge still opens the ordinary wave
  fetch pipeline. A live wave pipeline cannot be skipped.
- DMG CH4 retains a mask of live local phases, so quiet spans
  end before the next relevant noise-clock operation. When
  its settled oscillator has a silent output, the model can
  additionally defer its periodic prescaler/ripple/LFSR state
  and reconstruct the feedback/shifts on materialization.
  CGB instead bounds the span by its dot-based noise
  countdown and leaves terminal reloads to the normal path.

The raw-sample certificate is established separately in
`apu_certify_raw_quiet()`. It requires a valid mixer cache
(no changing DAC decay) and settled control while powered.
For an audible, running square, it conservatively ends
before the next possible duty edge, even if the resulting
code might happen to be unchanged. Wave/noise and control
events can revoke it before the next raw observation.

With resampler accumulator `A`, output rate `R` and internal
rate `F`, the maximum number of complete future raw samples
before an output boundary is:

```text
q = (F - 1 - A) / R         (integer division)
```

For each audible enabled square oscillator, this count is
also limited by `(counter - 1) / 4`, with a zero counter
treated conservatively as permitting no further quiet
samples. The result is retained in `apu_raw_quiet_samples`.

A scheduler request of `n` dots can then use at most
`min(n, 3 - apu_sample_clock + 4*q)` before the next
uncertified raw boundary. Here `apu_sample_clock` is the
number of dots already elapsed in the current four-dot
interval (0–3). The local wave/noise terminal conditions and
control certificate further restrict this prefix. Short
prefixes are left to the ordinary tick path when batching
is not worthwhile.

These certificates are invalidated at their actual input
boundaries. For example, the timer notifies the APU of
divider-input transitions (including resets); a register
write first materializes the deferred clock state, revokes
the quiet certificates and invalidates the mixer key. The
next local sampling aperture processes the changed inputs.
CGB speed-switch divider effects retain their own sampling
semantics rather than converting the old-speed edge into an
immediate frame-sequencer tick.

### Constant input does not mean constant filtered output

The high-pass stage models the coupling capacitor separately
for left and right mixer outputs. Its decay coefficient for
one four-dot raw sample is initialized as

```text
a = 0.999958^(4194304 / 1048576)
  = 0.999958^4
  ≈ 0.9998320105837
```

Let `x` be a constant mixer input and `c_0` the capacitor
state at the beginning of a run. With a connected DAC/mixer,
the modeled recurrence is

```text
y_k     = x - c_k
c_(k+1) = x - a*y_k
```

Even though the mixer input does not change, every
high-pass output and capacitor state generally changes.
Repeating a cached **filtered** sample throughout the
interval would therefore be incorrect.

The recurrence has a geometric solution. For a run of
`n` raw samples, define

```text
d   = x - c_0
S_n = 1 + a + a^2 + ... + a^(n-1)
    = (1 - a^n) / (1 - a)

c_n = c_0 + d*(1 - a^n)
sum of y_0 ... y_(n-1) = d*S_n
y_(n-1) = d*a^(n-1)
```

GoodBoy precomputes the three coefficients needed by
`apu_flush_analog_run<OutputBoundary>()`:

| Coefficient | Meaning |
| --- | --- |
| `charge = S_n * (1-a)` | Total capacitor-state change per unit initial difference. |
| `weighted_sum = S_n * R` | Contribution of all full raw samples to the integer-weighted resampling bin. |
| `last = a^(n-1)` | Filtered value of the last raw sample per unit initial difference. |

The initialization builds the geometric sum incrementally,
rather than evaluating exponentials or dividing by a
small `1-a` on the hot path. The table only needs to cover
`ceil(F/R)` raw samples (22 at 48 kHz), because a run is
closed at the output boundary. Each channel settles as
one capacitor update and one weighted-sum accumulation
per run. The boundary specialization also returns the
last filtered value for the fractional carry.

The calculation preserves the mathematical recurrence
of the existing four-dot HPF, up to ordinary floating-point
rounding differences. It is not a new output-rate high-pass
filter and does not presume the analog model itself is
an exact electrical simulation of every hardware revision.

### How the quiet path feeds the analytical filter

The combination is particularly useful because the
resampler coordinate already tells the APU how many raw
samples have elapsed. There is no need to maintain a
separate filter tick counter on the hot path.

The actual raw-quiet operation in `apu_clock.h`, excluding
debug accounting, is just:

```cpp
inline void apu_advance_raw_quiet(unsigned samples)
{
    apu_raw_quiet_samples -= uint8_t(samples);
    apu_out_accumulator += samples * APU_SAMPLE_RATE;
}
```

The cache holds the actual analog mixer levels and
connection state, and `analog_run_start` marks the first
unsettled resampler coordinate. Consequently,
`(apu_out_accumulator - analog_run_start) / R` is the
number of full raw samples whose filter contribution is
still outstanding. Skipping a raw visit does not remove
that sample from the filter.

If a live raw visit produces the same digital codes,
the mixer cache can avoid the DAC/routing calculation too.
Even if the key changes, the recomputed mixer may produce
the same analog input; equal levels may stay in the same
filter run. If the level or connection state changes,
the previous run is flushed using the **old** cached pins
before the cache is replaced. DAC shutdown decay keeps the
key invalid while the analog level is changing and therefore
prevents incorrectly admitting a constant-input run. With
the capacitors disconnected, their charge is retained.

Thus analytical HPF runs also benefit from constant inputs
encountered on the detailed path. The raw quiet certificate
is a stronger optimization: it avoids discovering that
constancy again at every four-dot boundary.

### Worked example: one 48 kHz output interval

Take an illustrative interval beginning at resampler
coordinate zero, with a stable connected mixer input.
After the first ordinary raw sample, suppose its mixer
certificate is armed, no local oscillator/control deadline
shortens the span, and the left input is `x = 0.5` with
initial capacitor charge `c_0 = 0.1`.

At 48 kHz each raw sample adds 48,000 integer units to the
accumulator. An output interval closes at 1,048,576 units.
The first sample has already advanced the coordinate to
48,000, so the raw certificate can admit

```text
q = (1048576 - 1 - 48000) / 48000 = 20
```

future whole samples. These may be consumed in several
scheduler windows, with no change to the number or position
of the guest dots. The next uncertified raw sample must
execute the ordinary boundary path.

| Step | Elapsed raw samples in bin | Accumulator | Filter work |
| --- | ---: | ---: | --- |
| First ordinary raw sample | 1 | 48,000 | Establish mixer input. |
| Certified quiet samples | 21 | 1,008,000 | Advance coordinate (+960,000); retain filter run. |
| Ordinary boundary sample | 22 | 1,056,000 | Flush the 22-sample run and close the output bin. |
| Start next bin | — | 7,424 | Carry the fractional final raw sample. |

The 22nd sample spans the output boundary: only 40,576
of its 48,000 units belong to the closing interval. The
remaining 7,424 belong to the next interval. The analytic
run must include the final whole raw capacitor update,
but the resampler must not include the full last
filtered value in both output intervals.

With `n = 22`, the coefficient table returns the equivalent
of 22 sequential capacitor updates, their weighted sum
and their final output. For the left channel in this example:

```text
c_22             ≈ 0.1014757022
last filtered y  ≈ 0.3985912569
weighted sum     ≈ 421655.7671
excess           = 1056000 - 1048576 = 7424
carry            = last filtered y * excess
                 ≈ 2959.1415

output PCM = (weighted sum - carry) / 1048576
           ≈ 0.3993002182
```

The next bin starts with accumulator and analog-run
start both equal to 7,424, and the mix sum initialized
to the carry. The capacitor retains the fully updated
`c_22`, because the last raw sample has already been
processed. Its fractional contribution is carried as
a held filtered value, not as another capacitor update.

The right channel uses independent input and charge
with the same run duration. The ordinary output-rate
low-pass filter remains downstream, and host PCM
delivery/stretching is separate again.

This example isolates the arithmetic of a constant run;
it is not a measurement of how frequently real games
admit a full twenty-sample quiet interval. Actual oscillator
and observation boundaries may split the window, while
the analytical run can still continue across those splits
if its analog inputs remain unchanged.

### CGB double-speed quiet credit

At double speed a CPU scheduling window often supplies
only one or two local APU dots. Reestablishing the same
quiet argument at each visit would give back much of
the saving. The CGB double-speed path therefore retains
a bounded local certificate across CPU windows.

`cgb_quiet_credit` packs remaining certified dots into
the low byte and consumed but unmaterialized dots into
the high byte. Its total is limited to 255. Adding
`0xff` for one consumed dot simultaneously subtracts
one unit of remaining credit and adds one to the deferred
dot count. A scheduler prefix can consume several at once.

The certificate ends before the first uncertified raw
sample or active wave/noise terminal and cannot cover
unsettled control or SRAM work. On exhaustion or before an
external input/observation, `apu_cgb_materialize_quiet()`
discards unused credit and transports **only the dots
already consumed**: the wave/noise countdowns where
applicable, local APU phase, partial four-dot sample
phase and completed raw-sample coordinate. The next
live edge retains the original absolute guest timing.

In particular, CPU-visible PCM reads on native CGB are
digital channel observations upstream of the mixer and
HPF. They flush the double-speed credit and reconstruct
the applicable square PWM state at the read aperture,
including the revision-specific readback behavior.
They do not require a fictitious host audio sample or
an advance of the coupling capacitor.

The ability to defer these local coordinates is independent
of both the CPU speed and host audio scheduling. In the
same way that the fused PPU path retains its fetcher phase
and final pixel latches, the APU can retain (or reconstruct)
its oscillator phases, digital observations, capacitor
charge and fractional resampling state without materializing
every intermediate operation. The optimization removes work,
not elapsed guest time or guest-observable behavior.

Relevant implementation in `src/apu.cpp` and
`src/apu_clock.h`:
`apu_control_transition()`, `apu_certify_raw_quiet()`,
`apu_try_advance_quiet_clocks()`, `apu_advance_raw_quiet()`,
`apu_flush_square_clocks()`, `apu_update_mixer()`,
`apu_flush_analog_run()`, `apu_complete_analog_interval()`,
`apu_cgb_double_quiet_prefix()` and
`apu_cgb_materialize_quiet()`.

Cartridge-generated sound is distinct from console sound. The
HuC3 model can mix an approximate buzzer overlay into the host
PCM path after console filtering. Native APU samples, channel
readouts and the console filter state remain unchanged.

## 8. Bus, cartridge and persistence boundaries

The memory bus owns address decoding and access rights; individual
mapper implementations own their control registers and mapped
device semantics. MBC1/MBC1M, MBC2, MBC3/MBC30, MBC5, MBC6, MBC7, MMM01,
HuC1, HuC3, TAMA5, TPP1 and Game Boy Camera share this pattern. Register writes that change
mapping refresh derived windows; ordinary ROM reads can index
the already mapped 8 KiB region rather than decoding cartridge
type and bank selection repeatedly. For the other mappers, the two halves
of every 16 KiB bank point to adjacent regions.

The external cartridge decoder retains a mapping for each 4 KiB half,
with a selected base, offset mask, read/write limits or selected device
register. Other mappers share their existing 8 KiB mapping across both halves. RTC register
values themselves are not cached as RAM. SRAM, EEPROM, sensor and
optical or MCU register devices can therefore share the bus mapping
structure without sharing unrelated semantics. CPU and DMA decode
the current mapping subject to their own hardware restrictions.

The cartridge loader owns ROM metadata and ordinary battery-backed
storage. MBC7 has its own serial EEPROM and latch behavior; host
motion is supplied through the input abstraction. Native CGB RP and
the Hudson shared cartridge optical endpoint are separate devices.
The cartridge endpoint is advanced by the guest coordinate and
not by the host sampling rate; it provides digital light input
and timestamped LED output. It does not imply a physical/network
IR transport.

MBC7 serial EEPROM retains a completed non-streaming command until chip
select falls; further clock/data bits cannot reinterpret it as a new
command. READ remains a streaming operation. Chip-select deassertion
initiates an accepted self-timed write/erase; nominal busy deadlines settle
through the existing guest-clock path. EEPROM contents and serial phases
remain in their existing persistence/state machinery.

### MMM01 multicarts

[`mmm01.h`](src/mmm01.h) models the four write-only register latches, the
one-way mapping latch, ROM/RAM write masks and multiplexed banking.
The cartridge loader recognizes a validated MMM01 menu header in the
last 32 KiB and normalizes legacy menu-first images into this physical
bank order in memory. The menu header remains the cartridge metadata
throughout the session, including battery/model selection and the boot
projection. The original ROM is not changed.

At reset the two ROM windows point to the final banks. Register writes
configure the game region and its banking permissions; setting mapping
enable locks the extended register fields until reset. The decoded
windows refresh on a latch change, so ordinary CPU and DMA reads retain
the existing fast path. Save states and rewind serialize only the four
raw latches for MMM01, plus the normal backing RAM and other hardware;
the existing restore rebind rebuilds the windows. The payload schema of
other mapper types is unchanged. MMM01 adds no clocks, peripheral events,
RTC behavior or link-specific scheduling.

The mapper follows [Pan Docs](https://gbdev.io/pandocs/MMM01.html) and
the linked hardware investigation. Unmapped ROM windows remain fixed;
RAM enable is honored before mapping, and a write setting the mapping
latch also commits its RAM mask. These edge cases and multiplex mode
still need physical-cartridge validation.

### TPP1 cartridge controller

[`tpp1.h`](src/tpp1.h) owns the private mapper latches and extended
1.0 header interpretation. A complete image is validated before its
ROM allocation or replacement of the current cartridge. The 16-bit
ROM selection, 8-bit RAM selection and MR3 mapping mode feed the same
decoded ROM/ERAM windows as other mappers; the lower ROM bank remains
zero, and selecting bank zero above 4000 is permitted. Control and RTC
latch registers mirror every four bytes. SRAM can be unmapped,
read-only or read/write. Missing hardware and invalid selections are
undriven, rather than wrapping into a different bank. Other mapper
backing arrays keep their existing sizes; TPP1 alone allocates its
actual ROM/SRAM sizes dynamically (up to 1 GiB/2 MiB).

TPP1 is a register encoding of the existing day-based RTC, not a second
RTC. The mapper translates weeks and weekdays into the shared
`live[5]` and `latched[5]` day count and translates MR4 to/from the
existing halt and sticky overflow bits. The original `advance()` uses
the same seconds/minutes/hours/day carry operation with a cartridge-
selected day period: 512 for MBC3/MBC30, 1792 for TPP1. No mapper owns
an RTC counter, divider, wall timestamp or duplicate latch. Guest-clock
and offline advancement, halt, latch, state and save entry points are
unchanged. TPP1 uses the existing 31-byte GBR v3 clock record and common
day-based RTC state layout; the wider day count fits in the existing
day-high byte. The original MBC3 bit masks and record remain unchanged
for MBC3. Invalid TPP1 clock fields are normalized when written to the
latch; reserved commands do nothing. The sub-3-microsecond unspecified
latch interval is not modeled.

The motor status is a hardware latch. Host intensity integrates the
selected speed on the existing frame-clock counter, carrying the
weighted division remainder across transitions and frame boundaries.
Restore rebinds derived windows and clears host duty accumulation.
Only TPP1 serializes its private mapper and enlarged SRAM; the previous
state schemas remain intact. The common host archive payload bound is
raised to 3 MiB (previous reserve sizes are retained for existing
mappers), and the unchanged rewind byte budget bounds large snapshots.
No new scheduler domain, guest-clock hook, network operation or
quiet-interval boundary is introduced. Writable flash and other TPP1
revisions are outside the implemented scope.

### MBC6 flash cartridges

[`mbc6.cpp`](src/mbc6.cpp) owns the two upper 8 KiB bank selectors,
and the two 4 KiB SRAM selectors. The Macronix flash device lives in
[`macronix_flash.cpp`](src/macronix_flash.cpp), shared with G-MMC1.
A mapped ROM window uses the normal cached pointer; only a mapped
flash window calls the flash device. The ordinary 16 KiB ROM and 8 KiB
RAM mapping is unchanged for other cartridge types. The memory
debugger identifies actual 8 KiB ROM banks followed by 128 flash
banks; SRAM banks are 4 KiB. Physical flash inspection is read-only
and mapped inspection never clocks the command device.

The flash command model implements physical-address unlock cycles,
128-byte buffered one-way programming, status and ID reads, sector
and chip erase, the hidden 256-byte area and sector-zero protection.
It follows [Pan Docs](https://gbdev.io/pandocs/MBC6.html) and the
[measured Macronix behavior](https://iceboy.a-singer.de/doc/np_gb_memory.html).
The nominal 1 ms programming and 6 ms erasure intervals use guest
master-oscillator ticks, following the lazy synchronization approach
of the MBC7 EEPROM. Flash work is settled at actual device access
or frame boundaries, not in the CPU, PPU or APU quiet-interval loops.
The CGB master clock is independent of CPU speed. Neither RTC nor
serial/link scheduling is modified. Exact busy timings and unmapped
bank-select behavior still need physical-cartridge validation.

The flash sidecar stores 1 MiB of main array, 256 hidden bytes and
one protection byte. It is separate from the regular SRAM sidecar;
the ROM remains immutable. Invalid existing flash images are reported
and not overwritten. The archive stores mapper latches, flash bytes,
command decoder, page buffer and remaining guest work; derived
mappings and absolute host/guest clock anchors are rebuilt on load.
Snapshots continue to be captured only at frame boundaries. The
per-slot payload limit is 2 MiB to accommodate the flash; existing
mapper schemas and the archive layout are unchanged. Rewind retains
the existing 128 MiB allocation cap, limiting flash-cartridge history to fewer
frames than ordinary cartridges.

### Nintendo Power GB Memory (G-MMC1)

[`gb_memory.cpp`](src/gb_memory.cpp) implements the MMC independently
of the flash device. The cartridge loader prefers a complete 1 MiB
flash dump accompanied by a 128- or 256-byte `.map` sidecar. The short
map is padded with erased bytes; an invalid sidecar cannot fall through
to inference. Without a sidecar, `cart_prepare` recognizes explicit
Nintendo Power filename tags for single games or official menu titles
for full multicart dumps. Standalone inference derives the mapping from
the validated cartridge header and pads shorter complete ROMs with
`0xFF`. Multicart inference reads the eight little-endian records
beginning at physical offset `0x1C000`, using the final/prototype menu
record strides of `0x200`/`0x800`. It validates each slot, embedded
header, flash extent and backup allocation, and encodes the physical
offsets directly. It refuses incompatible mappers and overlapping or
inconsistent allocations. The menu gets a 128 KiB MBC5 mapping with no
SRAM. Unused entries and unknown metadata remain erased; the marker
at `0x7F` is zero. No map file is synthesized on disk. Untagged ordinary
games continue through the usual mapper selection.

The normalized input ROM and map form the save-state identity; a battery
flash image is mutable and does not change that identity. Entry zero seeds
the initial mapping, including when a persisted flash image contains an
updated map. The inferred-map session uses a separate `.flash.inferred`
sidecar; genuine maps and MBC6 retain `.flash` and the existing file
format. Consequently a newly supplied map is not masked by previous
inferred flash contents. SRAM remains shared. Map provenance only
selects a host persistence path and is not guest hardware state.
Map fields follow [hardware documentation](https://iceboy.a-singer.de/doc/np_gb_memory.html);
the menu table layout is documented by [FlashGBX](https://github.com/Lesserkuma/FlashGBX/blob/master/FlashGBX/GBMemory.py).

G-MMC1 implements the six mapping types, per-game ROM and SRAM
offsets/sizes and physical address wrapping. MBC2 drives the full SRAM
byte, MBC1 retains a fixed lower ROM window and the MBC3 mapping has
no clock. MMC register access, protection unlocking, backup/restore
of MBC latches and flash bypass are modeled. Flash command decoding,
device timing, persistence and state fields are shared with MBC6; the
device ID and initial flash contents differ. Existing MBC6 archive
field order is retained. Physical debugger ROM banks represent the
64 writable 16 KiB flash banks; SRAM exposes 16 physical 8 KiB banks.
The CPU/DMA and mapped debugger access the same selected mapping;
debugger reads are non-mutating.

A reset-select requests a guest reboot at the next CPU dispatch boundary.
The selected physical header supplies the normal post-boot register and
palette initialization, including CGB compatibility mode; the original
ROM identity and physical model are retained. The host frame phase,
pacing settings, paused/fast-forward policy and cartridge contents are
not restarted. Ongoing flash work is settled and reanchored around the
guest clock reset. Network transport closes on this explicit guest
reset rather than carrying stale serial/IR timing across it. Ordinary
mapping commands do not change the link. The existing guest serial
reset is separated from host endpoint initialization so a locally
attached printer's callbacks remain registered. The MMC reset pulse
and short mapping/flash-bypass bus-contention intervals are functional
approximations rather than cycle-exact electrical simulation.

The MMC latches (including backed-up registers and partial commands),
shared flash hardware payload and full SRAM are stored in the same
state/rewind machinery as other cartridges. No RTC registers are
exposed and no separate host timer is used. Neither shared RTC
coordination nor CPU/PPU/APU quiet scheduling is modified. See the
[measured G-MMC1 and Macronix behavior](https://iceboy.a-singer.de/doc/np_gb_memory.html).

### TAMA5 mailbox and calendar

Like HuC3, TAMA5 separates the cartridge command device from the RTC.
[`tama5.cpp`](src/tama5.cpp) owns the five-bit ROM selector, command
selector, input/address/output latches and ready handshake. Its 32-byte
battery RAM uses the existing ERAM storage. The odd/even external
aperture implements the nibble mailbox; mapped debugger inspection is
non-mutating and there is no directly addressable physical SRAM window.
Only a bank-change command refreshes cached ROM pointers. The mailbox
is serialized as hardware state, not as part of the RTC battery file.

The MCU translates documented commands into operations on the TC8521
registers in `rtc.cpp`: timer stop/start, minute/hour pairs, alarm
control and direct access to four pages. RTC logic alone owns the four
pages, page/control register, digit carries, hour mode, leap phase and
shared divider. A new clock has a deterministic January 1, year 00
calendar, in 24-hour mode. Calendar writes preserve clock phase except
for the documented start/reset-seconds operation. Large offline gaps
are advanced by bounded calendar arithmetic. No new scheduler hook,
per-dot polling, link timing or quiet-interval restriction is introduced.
The MCU minute/hour read commands (46h/47h) settle the shared clock, then
return atomic cached register pairs. Corresponding RTC carries invalidate
them; the minute/hour pair-write commands (44h/45h) populate their
respective latches. A TAMA5-only optional two-byte state tail stores
nonempty latches; older payloads load with empty latches, and restoration
that retains the live RTC invalidates rather than restores historical
latches. The battery RTC format is unchanged.

The command decoder follows the [TAMA5 hardware investigation](https://gbdev.gg8.se/forums/viewtopic.php?id=469)
and the TC8521 register layout. Command readiness/completion timing,
invalid calendar digit behavior and
undocumented commands are not fully characterized; the buzzer/alarm
output itself is not emulated. Register storage does not imply full
alarm output emulation. Native cartridge validation remains necessary.

### Super Game Boy command-level mode

SGB2 is an explicit model with an appended stable hardware ID. It uses
the DMG scheduler and nominal 4,194,304 Hz clock, with the SGB2 CPU
handoff registers. No automatic ROM selection rule changes. CGB
compatibility overrides cannot select SGB2. The remainder of the
boot projection and internal hardware timing still use the DMG core.

[`sgb.cpp`](src/sgb.cpp) receives the two JOYP selection lines on
ordinary bus writes and processes complete 16-byte packets with a start
pulse, 128 LSB-first bits and a zero stop bit. Multi-packet commands are
bounded to seven packets. ROM header flags control command reception.
The receiver is separate from the CPU, timer, serial and RTC clocks.
Controller selection uses the JOYP multiplayer identification nibble;
host mappings retain their original aggregate behavior outside SGB2.
The optional extended mapping is a host preference carried on the
existing ordered input-map queue, not a new SGB command or emulated
register. The host tracks twelve logical actions, with the original
eight feeding the existing Game Boy buttons. When enabled with at most
one physical gamepad, the SGB snapshot forwards X/Y/L/R to the second
virtual controller's A/B/Left/Right lines. Real additional gamepads
always take precedence. The guest still selects the controller using
MLT_REQ and JOYP; DMG/CGB callbacks ignore the extra actions. The
existing save-state payload and timing paths are unchanged.

The SGB display receives the completed, unmasked DMG shade raster.
On both SGB1 and SGB2, a new transfer skips the command frame and captures
4 KiB from the next complete LCD raster, in 2bpp tile order. The first
LCD-on frame may delimit the command frame even when its pixels are not
published; synthetic LCD-off publications do not advance pending
transfers. The five-frame software hold interval is not a guarantee of
capture latency. Delaying capture for five frames can sample changed LCD
data or let a subsequent command overwrite a pending transfer, as
demonstrated by Momotarou Collection 2. Capturing the next complete
raster is an approximation to the SNES firmware's copy, not a model of
its individual DMA apertures. It neither reads VRAM behind the PPU nor
invalidates quiet spans. Active palettes, 20 × 18 attributes, downloaded
palette/attribute memory, 4bpp border tiles, map and RGB555 colors are
separate SGB hardware state; PCT_TRN loads only border palettes 4–6.
Freeze and LCD-off retain the LCD codes, whereas black and color-zero
masks suppress display without stopping reception. JOYP reads do not
clock or reset the packet receiver; ICON_EN disables commands separately
from the P15 controller counter. The serialized countdown byte retains
its existing range of 0–5 so previously saved pending transfers preserve
their remaining wait. New transfers start with a countdown of one.
The same state codec and frame hook serve normal execution, save-state
restoration and rewind.

The worker composes a 256 × 224 RGB555 raster into the presentation
mailbox, with the LCD at (48,40), and border nonzero pixels overlaying
the LCD. SDL_GPU and SDL_Renderer allocate a texture large enough for
either native raster and sample only the appropriate image region.
The GUI border toggle and screenshot crop are host-only. A handheld
frame still publishes the original 160 × 144 shades/colors, and follows
the original rendering conversion.

The state archive conditionally includes SGB2 protocol, display
memory and controller latch state. It contains neither the derived
composited RGB image nor host input identities, and does not change
the payload schema of DMG/CGB states. The raster is recomposed on
restore; existing quiet-path rebuilding, RTC policies and link
restrictions remain in force. No new per-clock hooks or scheduler
deadlines have been introduced.

SGB2 command support is based on
[Pan Docs' SGB command descriptions](https://eldred.fr/pandocs/SGB_Command_Packet.html).
Full SNES CPU/APU,
BIOS menu and full SNES-side timing emulation are outside this implementation.

### Game Boy Camera cartridge

[`gb_camera.cpp`](src/gb_camera.cpp) implements cartridge type `FC`
using the existing ROM decoder (six bank bits, including bank zero),
sixteen 8 KiB SRAM banks and the register aperture selected by RAM bank
bit 4. RAM reads and register accesses remain available with SRAM writes
disabled; an active capture blocks guest SRAM reads and writes. The
trigger register can suspend and resume the same capture. The 4 × 4
threshold matrix produces 128 × 112 pixels in ordinary Game Boy 2bpp
tile order at SRAM bank zero offset `0100`.

The camera consumes elapsed cartridge PHI clocks lazily. Physical DMG
borrows the wrapped frame coordinate; CGB uses the existing CPU-edge
counter, including double speed. No new per-dot scheduler callback,
quiet-path invalidation, RTC clock or serial transport is required.
Register/RAM accesses, frame boundaries, state capture and SRAM
persistence settle elapsed work. The nominal duration follows the
[Pan Docs camera timing](https://eldred.fr/pandocs/Gameboy_Camera.html);
pixel transfer during readout is modeled progressively, with an
approximate crop and analog exposure/edge response. After edge/filter
processing, relative five-bit gain (G=0 reference, G4 adds 6 dB) and signed
output-level offset are applied in fixed-point before clipping to the
ADC-like range. This models relative response, not absolute sensor
voltage or ADC calibration.

[`frontend_camera_ui.h`](src/frontend_camera_ui.h) owns camera
enumeration, permissions, SDL frame acquisition and image decoding.
The host supplies an immutable, cropped luminance frame through an
atomic shared pointer. The guest latches the processed tile data when
it starts a capture; no worker thread calls SDL camera functions.
The selected source and UI preview are host-only. A camera state's
registers, remaining guest clocks, transfer position and unfinished
tile data are serialized, while the lazy time origin is rebound on
restore. Other cartridge payload layouts are unchanged. Rewind uses
the same state fields; completed photos live in normal battery SRAM.

#### Read-only photo album export

The album reader ([`camera_album.cpp`](src/camera_album.cpp)) interprets
128 KiB raw SRAM in host storage, not a memory-mapped camera register
window. The two 30-entry index copies at `0x11B2` and `0x11D7`
are checked for signature, modulo-256 sum, XOR and unique contiguous
display ranks. A value of FF marks an unused/deleted slot; each active
slot's 2bpp tiles start at `0x2000 + slot * 0x1000`. The tiles decode
in 16 × 14 tile order with low/high bitplanes and the four native
grayscale intensities. See [documented Camera save format and
checksums](https://github.com/Raphael-Boichot/Inject-pictures-in-your-Game-Boy-Camera-saves)
and [physical slot research](https://www.insidegadgets.com/2017/07/11/learning-about-gameboy-camera-saves-and-converting-stored-images-to-bitmap/).

A frontend request is admitted only offline at normal speed (including
manual pause), with no pending rewind or preferences. The worker checks
eligibility again at its existing frame/instruction boundary and makes
a bounded copy through `cart_copy_camera_sram`. This directly copies
physical SRAM, without bank selection, mapped reads, time synchronization,
capture advancement or a battery write. The frontend owns the immutable
copy; decoding and drawing never access live SRAM. The host can also
decode an exact-size standalone save file without a running cartridge.
Reset/close, state restore and entering rewind invalidate the current
snapshot; imported file albums remain independent of emulation.

PNG export captures only the selected immutable decoded album, and runs
on a host async task using the existing exclusive numbered PNG writer.
No additional guest clock hooks, write paths, RTC phases or model/state
identities exist. The image data are native shades, unrelated to the
screen palette, printer paper or camera input source.


### One shared RTC implementation

[`rtc.cpp`](src/rtc.cpp) owns the live time, divider remainder,
calendar rollover, host persistence anchor and RTC file I/O for all
RTC-equipped supported controllers. The implementation is an
extension of the original MBC3 timing, not a second timebase:

```text
Core completed guest dots (model oscillator rate)
                       |
                       v
            rtc_advance_clocks / fractional seconds
                       |
              generalized counter carry
             /           |           \
       MBC3/MBC30/TPP1  HuC3 calendar    TC8521 calendar
       registers       <-> HuC3 MCU     <-> TAMA5 MCU
                     / alarm events      register commands

           RTC checkpoint -> persistence timestamp
           RTC load       -> offline wall-time progression
           RTC save       -> versioned .rtc file
```

The scheduler passes each completed clock batch directly to the RTC;
there is no RTC frame cursor or calculation of elapsed guest time from
a frame counter. The same canonical 4,194,304 Hz divider serves all
models at either CPU speed; SGB1's faster guest clocks are converted
with the existing carried remainder before entering that divider. The core's existing frame counter is
consulted at persistence boundaries only to **label** an already
advanced state with the correct host timestamp, not to advance it.
MBC3 retains its halt/latch and invalid binary-counter behavior.
TPP1 uses these same live and latched register arrays, the original
halt, overflow and `advance()` operation, and its own day-counter
period of 256 weeks. The mapper translates register encoding without
introducing a new clock dispatch, state payload or save-file layout.
For HuC3 the shared rollover logic produces minutes and 12-bit
day carries. The MCU can submit a timestamp write; its own master
timestamps order command/alarm
events within an already-accounted interval. The MCU neither
accumulates RTC clocks nor holds a duplicate live calendar. When command
61 accepts a calendar write, HuC3 shifts supported active alarm entries
in a terminated list by the same minute/day offset, preserving repeat
and terminator flags. This occurs in the existing command completion
before RTC commits the calendar; ordinary carries, rejected writes,
disabled entries, unknown extended formats and unrepresentable ordinary
dates do not rewrite the table. A coincident automatic alarm is serviced
through the existing minute dispatch and may defer the pending command
through the tone deadline. Exact firmware service times and collision
priority are not measured; no new RTC or MCU clock path is introduced.
TAMA5
uses the same divider and elapsed-seconds dispatch for the TC8521
calendar, including month lengths, leap years and 12/24-hour mode.
Its MCU only reads and writes RTC-owned registers.

During ordinary running, host-clock sampling records a persistence
anchor, not additional guest calendar advancement. Offline elapsed time
is applied once when a versioned RTC file is loaded. Optional idle-pause
catch-up and real-time RTC during fast-forward reuse the same clock
arithmetic (see [RTC policies](#rtc-pause-and-fast-forward-policies)).
A backward wall adjustment cannot rewind the RTC. Only RTC code
encodes/decodes RTC save fields; the mapper provides its actual RTC
register data, not a wall clock or a second calendar.

The original clock record preserves two distinct fractional quantities:

- The Q0.32 guest divider remainder at byte offset 23 represents the
  fraction of a guest second not yet carried into the live calendar.
- The nanosecond field at byte offset 27 is the fractional part of the
  Unix wall timestamp, paired with the whole Unix seconds at offset 15.
  It is not a second guest divider.

On load, the complete saved wall timestamp is subtracted from the
current wall timestamp. Whole elapsed seconds and the fractional
elapsed interval are applied to the guest clock and its saved
remainder, retaining the original Q0.32 arithmetic. The timestamp
nanoseconds are not added independently as guest time. The
[shutdown timestamp path](#rtc-shutdown-checkpoint-and-frame-pacing)
ensures that this wall anchor describes the same completed guest
clocks as the divider and calendar.
All variants write one GBR v3 format through one save function.
The common 31-byte clock record contains mapper-specific clock data,
wall timestamp and fractional phase.
Additional actual RTC register data belongs to the same record
(HuC3 alarm programming and latched status, or TAMA5 register pages),
not the external SRAM dump. TAMA5 packs page 0 into bytes 4–10,
PAGE/control at byte 11, and appends three seven-byte register pages
after the base record (52 bytes total). Existing MBC3/MBC30 and HuC3
records retain their exact layouts. TAMA5 accepts GBR v3 only. Derived aliases, caches, mailbox and transient MCU execution
state are not serialized. The original GBR v2 timing offsets and
units are preserved. One loader accepts only GBR headers (versions
1, 2 and 3).
The file is named by appending `.rtc` to the full ROM filename.
A missing file is an ordinary new-save case. An existing unreadable or
malformed file is rejected with a reason; the RTC blocks saving over
that file for the session unless a valid load subsequently succeeds.
A new cartridge session validates its RTC file again. The loader
validates the payload before committing it. A change to
timestamp handling does not change the file layout or units and does not
require a version bump. Future changes to the serialized format must
increment the version and preserve compatible readers.

### Offline cheat policy

Cheat rules are host-owned immutable frontend snapshots, installed by the
emulation worker. Game Genie substitutions are applied after normal ROM bus
arbitration, against the original mapped bytes; debugger reads and writable
flash paths remain raw. GameShark freezes use a restricted storage-only
write path at the existing completed-frame boundary, before the state/rewind
capture, without advancing guest clocks, accessing RTC registers or producing
serial events. The master switch defaults off on load/reset. Sidecar data
is independent of the save-state schema, and effective rule changes discard
rewind history. Link attachment and cheat activation are mutually exclusive.

### Save states: boundary, schema and restore

Save states are a second persistence mechanism, distinct from battery
SRAM/EEPROM and the GBR RTC file. The worker's `core_save_state()` in
[`emulator_core.cpp`](src/emulator_core.cpp) is the owner of the operation;
the UI sends a slot number and a load/save request. Both operations
require a loaded cartridge and a fully disconnected link (including
no printer, Mobile Adapter, infrared session, listener, reconnect or live peer pause);
they stop fast-forward.
Capture requires a completed scheduler frame boundary, including the
usual final instruction overshoot, or the initial frame-zero boundary.
An early return from a serial hold is not a completed frame. Loading
does not require executing extra guest clocks merely to align time.
No snapshot is taken from within an instruction or a serial callback.

#### Hardware payload and archive

[`save_state.h`](src/save_state.h) serializes explicit, bounded fields
in little-endian order rather than copying C++ structures. Each device
owns its own field sequence. The payload includes:

- CPU, interrupt, timer and DMA state; CGB clock domains, speed-switch
  stage, half-dot phase and frame position.
- Memory contents, mapper banking/registers, SRAM/EEPROM, applicable
  MBC7, HuC3, TAMA5, camera capture and cartridge infrared state; joypad and serial hardware.
- PPU timing, fetcher, FIFO, pixel/output latches and LCD images.
- APU hardware, native sample phase and high-pass filter capacitor
  state, so restoring does not arbitrarily discharge the filter.
- Applicable RTC live and latched registers, divider phase, calendar
  and RTC-related hardware state. When keeping the live RTC on a TAMA5
  restore, the live calendar, hour mode, leap phase, timer enable and
  divider remain current; alarm/auxiliary registers, page selection,
  alarm enable and MCU latches are restored. Restoring the saved RTC
  instead restores all clock registers and the divider.

Before capture, any elapsed lazy hardware work that belongs to the
serialized state is materialized without ticking an oscillator again.
Derived mappings, lookup tables, cache entries, quiet interval
certificates, host playback buffers, diagnostic histories, physical
input bindings, host pacer deadlines, socket state and window resources
are not portable guest state and are not serialized.

[`state_storage.cpp`](src/state_storage.cpp) stores nine slots in one
file, appending `.state` to the complete ROM filename. Archive format
`GBSA` version 2 and guest payload schema version 1 are independent.
The v2 directory reserves a tenth entry for optional host timestamps;
nine entries remain guest slots. The archive identifies the exact ROM
bytes by size and a 64-bit FNV-1a hash. These checks detect accidental
mismatch/damage, not authenticate untrusted data.

| Archive field | Size |
| --- | ---: |
| Magic, archive version, ROM byte count and hash | 20 bytes |
| Nine ordered guest slot entries, each with schema version, model, compatibility request, payload length and checksum | 162 bytes |
| Reserved metadata entry (metadata schema 2) | 18 bytes |
| Directory checksum | 8 bytes |
| Nonempty guest payloads, concatenated in slot order | At most 2 MiB per slot |
| Optional metadata payload, nine signed 64-bit UTC Unix-second timestamps (zero means unknown) | 72 bytes |

The old v1 directory is 190 bytes; v2 is 208 bytes. V1 archives remain
readable and upgrade on save; v1-only readers cannot read v2. Metadata
has its own length/checksum/version validation; missing or damaged
metadata does not invalidate intact guest slots when the directory is
valid. The metadata is a wall-time label, never RTC input.

The slot manager inspects the archive through the existing worker. For
compatible checked payloads, the normal validation traversal extracts
detached LCD and SGB compositor inputs into local buffers without applying
the saved state. An 80 × 72 preview is sampled from the 160 × 144 guest
screen (SGB's LCD area, not its border). The frontend maps monochrome
shades to the selected host palette. Incompatible or damaged payloads
do not restore guest memory just to get a preview. No thumbnail pixels
or framebuffer duplicate are stored in the metadata entry.

The archive directory and selected slot are validated before loading;
a corrupt unrelated payload need not prevent reading a healthy slot.
When updating a slot, the other occupied slots must be readable so
they are not silently discarded. A sibling `.state.tmp` directory is
acquired as a write guard before reading the previous archive, then
the complete replacement is written and renamed into place. A failed
write does not deliberately delete the old archive. A crash can leave
the guard directory behind; do not remove it while another writer is
active. This is not a guarantee of disk durability through power loss.

#### Restore and invalidate

1. Validate the ROM identity, archive and payload versions, the exact
   physical model and requested compatibility mode, then validate the
   entire field stream and size without assigning guest state.
2. Settle an opted-in idle-pause RTC catch-up first. Apply the saved
   hardware fields; each subsystem rebuilds/rebinds its derived state
   and invalidates obsolete quiet-path information. The original model
   and guest frame phase remain the restored ones.
3. Discard old host PCM and re-establish delivery and pacer anchors at
   the restored coordinate, retain the current pause policy, republish
   the LCD and refresh active diagnostics. Live input and rumble are
   resynchronized, not replayed from the historical host devices.

By default, the live battery clock and its divider/calendar phase stay
current; the saved guest latch and associated hardware state are
restored. An explicit preference instead restores the saved live RTC
as well. In both cases the RTC persistence anchor is re-established
for the current host instant, not imported from the save-state date.
The hardware latch can legitimately differ from the current live time
until guest software latches again.

A state includes the cartridge's in-memory battery RAM/EEPROM. Loading
does not directly write the battery files, but later normal cartridge
persistence can save the restored RAM. Save-state archives are not a
substitute for independent battery-save backups. The format is versioned
rather than promising compatibility with future hardware-state schemas.
Optimize or redesign caches without changing the state format; if the
serialized hardware fields change, update the payload schema deliberately.

### In-memory rewind

Rewind reuses the same checked hardware-field serializer and restore
path as disk save states, without a disk archive or separate schema.
[`rewind_history.h`](src/rewind_history.h) holds a worker-owned deque of
completed-frame hardware payloads. The configured retention is
`RewindSeconds` (0 disables capture, maximum 30); it retains at most
60 snapshots per requested second plus the present snapshot, with a
128 MiB payload allocation cap. The oldest entries are discarded as
needed, so the actual duration can be shorter for cartridges with
large RAM. Failed capture disables history for that session rather than
interrupting guest execution or retaining a discontinuous ring.

The worker captures only at a completed frame, including frames run
while fast-forwarding. While rewinding, it waits on a host deadline
and validates/restores the snapshot selected by `FastForwardSpeed`
(2–16 frames earlier at each nominal frame interval). Intermediate
snapshots are skipped, not executed or individually restored. Only after
a successful restore does it discard the newer entries. At the oldest
entry it holds position without running the guest. Release resumes from
the restored state; a manual pause remains in effect. Audio is suppressed
and host pacing/input/diagnostic publication are re-established by the
shared restore path. Rewind never executes the CPU or dispatches backward
peripheral clocks.

The default RTC policy preserves the live calendar and divider while
restoring the saved guest latch. At rewind exit, the existing offline
RTC catch-up settles the elapsed wall interval once if the guest was
running or opted into idle-pause catch-up. With `RTCStateRestore` enabled,
the restored RTC calendar/divider are historical too. No additional
RTC clock path or imported host timestamp is needed.

History is cleared on ROM/reset transitions, state load, link attempts,
changed RAM edits and partial-frame debugger stops/steps. The session
worker excludes live/reconnecting BGB, printer, Mobile Adapter and infrared devices;
rewind and fast-forward cannot run together. Only hardware payloads
are retained: no derived cache, quiet-path certificate, dialog, socket,
input binding or host deadline becomes rewind format state.

## 9. The host boundary: frame pacing, audio and serial networking

The emulation worker advances the guest frame counter by the
elapsed dots regardless of whether all devices ran scalar steps
or a certified quiet path. At a frame boundary it settles
relevant RTC and cartridge state, applies queued input, publishes
the frame and handles host pacing and serial transport servicing.
Presentation and device audio can run independently from the guest
instruction path.

### Frame pacing

[`host_pacing.h`](src/host_pacing.h) advances the frame target by
the exact 70,224 / 4,194,304-second period, carrying fractional
nanoseconds. One frame of guest time is always the same length.
The host delivery deadline is a separate constraint on when the
next frame may be released. Host lateness creates recoverable time
debt, not a reason to reset the guest timeline. Multiple guest
frames can be executed in recovery, subject to the actual delivery
cadence, audio budget and permitted overspeed. The default cap is
115% of nominal speed; Preferences and `-max-recovery-overspeed`
specify the percentage points above 100. Zero disallows overspeed. No burst credit accumulates during
a stall. Link connect/disconnect establishes a new host epoch
so an unrelated session's debt is not carried forward.

### Pausing, frame advance and fast-forward

These are host execution policies layered on the same core scheduler,
not alternate emulation implementations.

| Policy | Guest execution | Host audio delivery | Link |
| --- | --- | --- | --- |
| Running | Ordinary frames, subject to normal pacing/recovery | Adaptive PCM | Allowed |
| Paused | None until a pause reason clears or a permitted step occurs | Suspended | Protocol serviced; local pause signaled |
| Frame advance | One ordinary completed frame per accepted request, remaining paused | Suppressed for the step | Fully disconnected only |
| CPU step | One atomic CPU dispatch per accepted request, remaining paused | Suppressed for the step | Fully disconnected only |
| Fast-forward | Ordinary frames with shorter host deadlines (2–16×) | Muted | Fully disconnected only |
| Rewind | Restore an older completed-frame payload (2–16×); no guest clock dispatch | Muted | Fully disconnected only |

Manual pause, Preferences and peer pause are independent reasons.
No pause interval is converted into CPU, PPU or APU clock debt.
Frame advance requires manual pause with no link or pending listener/
reconnect. The normal frame loop accounts for all guest devices and
the usual instruction overshoot. Audio synthesis and filtering continue
as guest hardware, while host delivery is suppressed. Pacer anchors
are reset on the return to idle pause, rather than accumulating a
catch-up burst.

Intentional fast-forward uses its own `host_fast_forward_pacer` in
[`host_pacing.h`](src/host_pacing.h), separate from ordinary recovery.
The nominal guest frame is still 70,224 dots; only host release
deadlines change. Hold/toggle input is a host request, and the worker
verifies the session can run before accepting it. Pause, session or
link transitions, state operations and focus loss stop it. No listener,
connection or reconnect is permitted while it is active. On exit,
host delivery is reset/reanchored rather than feeding old fast-forward
audio or time debt into normal recovery. Quiet-path admission and clock
accounting remain the same for ordinary frames and accelerated frames.

### CPU debugger boundaries

The breakpoint table and one-dispatch resume exemption are host-only
worker state in [`cpu_debugger.h`](src/cpu_debugger.h). The frontend receives
a copied register/latch snapshot at a scheduler boundary; it never
reads mutable hardware from the SDL thread or accesses the guest
memory bus to inspect IF/IE.

The floating CPU viewer sits alongside the PPU/APU viewers and
uses the existing copied CPU snapshot. It shares the main ImGui context
under SDL_GPU; its keyboard and mouse events are isolated from guest input.

The worker additionally decodes a bounded 18-instruction window at
the PC or a host-requested address, using [`cpu_disassembly.h`](src/cpu_disassembly.h)
and the existing SM83 opcode tables. [`memory_bus_debug_peek()`](src/memory_bus.cpp)
reads only the already-decoded ROM, VRAM, SRAM, WRAM/echo, OAM and
HRAM backing storage (and IE). A mapped device or live I/O read is
unavailable rather than invoking a guest bus operation. Thus peeking
neither materializes quiet intervals nor observes RTC, IR or other
cartridge-device registers. Decoding is static, not a reconstruction
of an in-flight bus or opcode prefetch. Instruction lengths are bounded
to the three-byte buffer before narrowing and operand reads cannot
write outside it. Address changes wake the
paused worker without dispatching guest clocks. Clicks use the
last rendered disassembly rows rather than a potentially newer PC
snapshot. No disassembly work occurs when the viewer is closed or
the link is active.

When the debugger window is visible, at normal speed and fully disconnected, the
worker may select a specialization of the ordinary frame loop that
checks the current PC before a dispatch. With no armed breakpoints the
ordinary frame loop has no per-dispatch breakpoint check. Candidate
addresses use a bitmap before resolving bank metadata; entries are sorted
by address and bank, with an explicit any-bank scope. An optional
register or mapped-memory-byte predicate is evaluated only at a candidate
dispatch using the existing register state or side-effect-free debug peek;
unavailable bytes never match. The one-dispatch
resume exemption identifies the observed address and mapped bank. The check
includes the HALT instruction's overlapping first prefetch but not
later idle M-cycles. A breakpoint uses the existing manual pause
reason, and resuming exempts only the stopped boundary from detection.
An interrupt or DMA arbitration may occur in that atomic dispatch.

Single stepping uses the existing `cpu_tick(0)` dispatch and shared
paused-frame audio/pacing cleanup. It does not batch HALT idle cycles
past the requested dispatch, but the normal PPU/APU/timer quiet paths
remain eligible. The same guest clock scheduler advances devices and
the RTC; the existing optional offline RTC catch-up settles idle
paused time before stepping. No timing caches or debugger metadata
enter the save-state schema. A partial-frame stop or single step clears
rewind history; capture resumes only at a completed frame. Frame
advance uses the normal frame loop and skips breakpoint detection.

No debugger execution request is accepted while a listener, handshake,
connection, reconnect or peer pause is active. The worker also
rechecks transport eligibility; an exact-edge serial callback cannot
publish a CPU-boundary snapshot or execute a debugger command.

### Host-only debugger workflow

The optional immutable symbol index and fixed-capacity trace buffer are
defined in [`debugger_tools.h`](src/debugger_tools.h). The main thread
parses the user's symbol file and submits the index with the cartridge
generation; only the worker owns active breakpoint/watchpoint entries
and trace capture. A scoped observer is installed only around an eligible
normal-speed frame or instruction step. It observes sampled opcode and
operand bytes and successful instruction retirement; never performs
additional guest bus reads or clock advances; and is detached on every
return. Capacity is reserved up front and disabled tracing performs no
trace allocation or formatting. Mapped-bank metadata comes from the
existing pure memory-viewer mapping, not device registers. Retained
prefetch bytes have unknown source bank rather than speculative provenance.

Stopping publishes the immutable capture, which can be formatted and
written on a host background thread without touching emulation or the
guest state archive. Reset, state restoration, rewind, fast-forward,
unsafe execution scopes and intentional RAM/cheat edits break trace
continuity. Watchpoint list navigation and removal validate the current
paused publication revision and exact address/bank entry on both threads.
Named passive watches and explicit mapped-address byte searches also use
the existing debug peek. The search snapshots readable mapped bytes
at the user's request and compares refinements (exact, changed, unchanged,
increased or decreased) against the previous search results. No active
polling of I/O, register side effects or new guest bus cycles are needed.
The worker owns the watch list and immutable published search result.
No persisted hardware schema, RTC policy, or transport callback changes
are required.

### Paused memory viewer

The separate native SDL memory viewer publishes no hardware pointers.
The worker copies a single 256-byte CPU-address-space page through
`memory_bus_debug_peek_bank()`, with per-byte access permissions, actual
bank bounds, mapped bank and PC. Publication requires an offline,
manually paused instruction boundary. Opening, closing, changing banks
and navigating the viewer are host requests, not CPU dispatches. Go to
PC uses the copied instruction-boundary PC and restores mapped mode.
A physical bank coordinate is bounded by the cartridge's actual ROM/RAM
storage or the physical CGB VRAM/WRAM banks. It does not write MBC,
VBK or SVBK registers. An edit carries the published page revision;
both submission and execution check that it still refers to a writable
byte in the current paused page and bank, with no active transport,
modal pause, rewind or fast-forward.

`memory_bus_debug_write()` modifies the decoded or explicitly selected
backing RAM cell directly, including MBC2 nibble masking, legacy SRAM
mirrors, WRAM echo and physical CGB OAM aliases. Explicit SRAM selection
bypasses CPU RAM enable and device mapping only for the backing SRAM,
never the peripheral. ROM, interrupt enable, live I/O, MBC7 EEPROM and
device register windows are protected.
No CPU bus write, clock dispatch, device callback or RTC policy change
is introduced. Already sampled CPU/PPU hardware latches are retained.
VRAM/OAM changes revoke the PPU's derived quiet certificates and refresh
visible diagnostics without executing raster dots. Unchanged/rejected
edits do not invalidate anything; actual edits clear the rewind ring.
The existing state format and battery-backed SRAM save path handle the
modified bytes without new serialized fields. The viewer performs no
memory inspection when closed.

Memory comparison uses the same passive backing-bank inspection for two
immutable host captures. Each records ROM/model identity, PC, requested
range, availability and effective banks. Comparisons require compatible
identity and coordinates; unavailable bytes and bank changes are distinct
from value changes. Captures can be viewed or exported without guest reads,
clock dispatch or new serialized state.

#### Memory access breakpoints

The worker owns `memory_watchpoints` in
[`memory_debugger.h`](src/memory_debugger.h). Each host-only entry
contains a CPU address, optional physical bank qualifier and independent
read/write flags. The UI submits revisions of paused memory pages;
arming/removing a watch does not read or write guest memory. Address
bitmaps reject nonmatching accesses before a bank-qualified lookup.
Bank qualification uses the existing decoded mapper output, including
the pre-write mapping for MBC control writes.

The observer in `cpu.cpp` is installed only for an armed, offline,
normal-speed execution slice. It observes resolved CPU read bytes
(including opcode, operand and retained HDMA prefetch samples) and
issued CPU write cycles. The phased bus implementation and retained
fetch pipeline are unchanged; multiple electrical observations within
a read/write cycle do not create multiple watch events. Autonomous DMA,
peripheral-internal accesses, debugger peeks/edits and trace dumps are
not CPU access events. Already retained data is not re-sampled to
produce a watchpoint. An unarmed CPU access only tests a null observer;
the ordinary scheduler specialization has no watchpoint stop check.

The first matching event in a dispatch is recorded with its access
type, address, byte, mapped bank and dispatch-start PC. The worker
checks it only after `cpu_tick()` returns, uses the existing manual
pause reason, and publishes the watched page. Resume executes the
next dispatch normally: unlike a pre-execution breakpoint, no skip
exemption is required. Partial-frame stops clear rewind history.
A watchpoint never introduces clocks, modifies a guest latch or
disables a peripheral quiet certificate. The observer is removed
on every slice exit and is not installed during link, fast-forward,
rewind, frame advance or single stepping. Watch metadata is not
serialized or restored with guest state.

### RTC pause and fast-forward policies

The RTC is the single battery-backed peripheral with explicit policy
choices for elapsed time beyond normal guest clocks. These choices do
not drive the CPU, PPU, APU, serial or other cartridge devices.

| Policy | Default | Behavior |
| --- | --- | --- |
| Keep RTC running while paused | Off | If enabled, apply idle-paused elapsed time via the existing offline catch-up arithmetic. Otherwise freeze between executed frames. |
| RTC follows fast-forward speed | On | If enabled, advance by the guest dots executed. Otherwise advance the same RTC divider by normal elapsed monotonic time. |
| Restore RTC when loading or rewinding | Off | If enabled, restore live calendar and divider; otherwise retain current live state and restore the guest latch/hardware. |

Pause catch-up is settled at synchronization boundaries (for example
before frame advance, CPU step, state capture/restore, policy change, resume or
shutdown), not by running the guest in the background. The frame
advanced while paused contributes ordinary guest time; idle catch-up
does not count the same interval again.

The real-time fast-forward option uses a monotonic elapsed-time anchor
and retains the fractional remainder when converting elapsed host time
to RTC ticks. It replaces, rather than adds to, accelerated guest-clock
contributions. Checkpoints, policy transitions and RTC register
observations settle the relevant pending time; halt semantics remain
in the shared clock code. HuC3 MCU service deadlines retain their
guest-clock ordering. These optional policies reuse the existing
divider and rollover machinery, not a second calendar implementation.

### RTC shutdown checkpoint and frame pacing

The RTC is an example of why **executed guest clocks and host delivery
time must remain separate, but the persistence record must pair them
correctly**. All cartridge clocks have already been passed into
`rtc_advance_clocks(clocks, true)` before the core reaches a frame
boundary under ordinary guest-clock progression. Host pacing is not
part of that RTC advancement; the optional paused/fast-forward policies
above explicitly select different elapsed-time contributions.

At a completed frame, `rtc_checkpoint()` commits a pending wall
timestamp before host waits. If the pacer schedules a sleep,
`rtc_pacing_complete()` replaces that timestamp with the scheduled
delivery time, including any guest-dot overshoot already counted
when the clock window crossed the nominal frame boundary. No
additional guest clocks are delivered to the RTC. The actual host
wake/release instant is also recorded, since a host sleep can return
late without the guest having executed any additional dots.

At startup, the core initializes and loads RTC state after device
initialization and immediately before establishing the frame-pacer
epoch. This applies the offline interval at the transition into guest
execution, not at an earlier UI/cartridge selection stage.

```text
Guest execution of a completed frame         Next partial frame
 |----------------- dots ------------------|----- p dots -----X quit
             RTC ticks counted                     RTC dots counted

Host delivery                    scheduled target D
                                 |  actual release R
                                 |  |                 X shutdown
                                 |  |---- guest execution ----|

Saved timestamp, when the projection is valid: D + p / 4,194,304 s
```

Here, `p` is the **already-completed** dot position relative to the
nominal frame boundary, including any admitted-window overshoot.
For clarity, the diagram is schematic rather than a timing waveform.

A final wall-clock sample alone is insufficient. Guest clocks may be
executed more quickly than their nominal period. For example, 12,000
dots correspond to approximately 2.861 ms of guest time; if that
window executes in 0.300 ms and GoodBoy exits before normal pacing
settles its timestamp, saving the earlier execution-time sample
would count about 2.56 ms again as offline time next time the
cartridge is loaded. Repetition produces a directional clock drift,
even though the divider itself is accurate.

#### Timestamp anchors, not a second RTC clock

For normal guest-clock advancement, the RTC-specific frame bookkeeping
is kept in the core for persistence:

- `core_rtc_frame_anchor` is a host steady-clock coordinate for the
  guest frame boundary. It uses the actual scheduled delivery target
  after pacing, or the current host instant adjusted for the completed
  dot position when there is no sleep.
- `core_rtc_execution_anchor` describes actual frame release at the
  same guest coordinate. Comparing against it separates ordinary
  wake jitter from late execution of the next partial frame.
- `core_rtc_frame_phase()` converts the existing `frame_clock_counter`
  to nanoseconds by dividing by 4,194,304 Hz. This is an offset with
  which to label the current state; it is never fed to the divider.
  Native CGB double speed still uses LCD dots, not CPU T-clocks.

When no peer wait invalidates the projection and the partial window
has not genuinely run late relative to its release coordinate, the
core commits `core_rtc_frame_anchor + core_rtc_frame_phase()` through
the existing `rtc_pacing_complete()` callback. This maps the projected
steady-clock instant to a Unix wall timestamp. A genuine host or
peer delay retains the established checkpoint behavior; an actual
peer hold at the frame boundary re-establishes the projection
coordinate from release rather than projecting through the hold.
Outstanding wall-clock debt is not repaid by adding guest RTC clocks.

On orderly shutdown, the timestamp is settled **before** closing
link/audio devices and saving SRAM. If the projected timestamp is
still in the future after that cleanup, the host waits until it arrives
before publishing the RTC file, with no guest ticks during the wait.
This prevents an immediate reload from encountering a future-dated
persistence anchor. A halted RTC does not accept a running-clock
projection and does not require that wait. `rtc_save()` retains the
settled timestamp; it does not reanchor the already-committed state
after ordinary shutdown I/O.

This correction preserves all runtime clock and rollover arithmetic,
all frame targets, overspeed and audio-catch-up limits, the BGB
transport and the existing GBR file layout. The reuse of the
existing frame counter is strictly a timestamp projection; the
persistence correction never alters how many clocks the RTC receives.

The deterministic lifetime tests reduce a partial-frame timestamp
error of up to 14.199 ms to below 2 ns. Real Linux restarts show
small remaining host timing variation rather than the previous
systematic overcount. Repeated Pokémon Gold restarts under Windows
also maintained synchronization in manual use, with minor
bidirectional variation. See [the RTC shutdown tests](TESTING.md#integration-and-native-verification)
for the separate lifecycle, real-host and regression results.

### Audio delivery

Raw guest PCM is generated independently of the host pacer. The
host audio layer buffers stereo PCM, estimates production rate
and uses waveform-similarity overlap/add (WSOLA) to adapt tempo
while approximately preserving pitch. Crossfaded recovery joins
buffered samples where needed at higher recovery speeds. This is
a host-output policy: changing consumption rate or recovering
from a network wait cannot alter DIV, channel frequency, PCM
registers or the PPU's clocks.

### Serial networking

[`serial.cpp`](src/serial.cpp) implements SB/SC, divider-derived
bit timing, internal/external clock selection and serial IRQs.
Native CGB supports fast serial and retains the selected
master's transfer timing independently of the receiver's CPU
speed. [`link_bgb.cpp`](src/link_bgb.cpp) is the TCP transport and
peer synchronization layer, not a second serial hardware clock.

The BGB wire timestamp uses 2,097,152 ticks per second (guest
LCD dots divided by two), remaining invariant when either
CPU changes speed. Peer clocks may have different origins and
wrap; GoodBoy maintains a relative reference, distinguishes
continuous clock reports from serial-event timestamps and can
reacquire a usable reference around serial events. A network
packet supplies link information; the guest serial controller
retains its own transfer boundaries.

BGB status packets carry both running and paused state. The transport
tracks the union of local and remote pause, freezes the reply-time
coordinate while paused and shifts any outstanding master-reply and
deferred-passive host deadlines by the held duration on resume.
The corresponding guest edge deadlines and bit counters are unchanged.
This avoids treating a user opening Preferences or a BGB menu as a
serial timeout. Host polling continues so that a later resume or
disconnect can be processed. Closing a listener does not close an
already accepted peer.

Peer lead limits extra catch-up at the default two-frame allowance.
A separate six-frame threshold can stall frame delivery, and
bounded turnaround allows deferred serial work required for a
peer reply. The ordinary frame pacer remains in use. Repeated
clock reports during reply waits represent liveness without
inventing guest time. These mechanisms do not guarantee an
exact lead under every transport condition; the transport includes
qualification and no-progress handling. See
[BGB-protocol.md](BGB-protocol.md) for wire protocol findings and
the historical stress tests.

### Game Boy Printer

[`gb_printer.cpp`](src/gb_printer.cpp) is an external serial endpoint,
owned by the frontend worker. It receives individual bits through the
existing internal-clock exchange callback; SC writes arm reception,
and the existing serial controller still owns shifts, DIV phase and
interrupts. The printer and BGB transport are mutually exclusive,
including listeners, handshakes and reconnects. Attaching or removing
the printer does not change the core clock or RTC policy.

The printer decodes packet framing, checksums, compressed/uncompressed
tile data, palette, margins and exposure. An empty DATA packet marks
the end of the image. Packet recovery uses a nominal 5.12 ms inter-edge
timeout; 125 ms of guest-clock idle resets the protocol/buffer when the
printer is not busy. The serial callback and completed-frame service
settle deadlines using guest dots, not host sleeps or per-dot polling.
While printing, busy DATA is ignored, INIT does not interrupt the job,
and BREAK cancels printing but not feed-only operation. Completed jobs
reject further DATA until INIT or idle reset. Print/feed completion is
estimated from band, margin and copy counts; pause stops guest time.
Mechanical timing and thermal density are approximate.

The receive buffer and paper history are external device state, not
part of the hardware save-state format. Attaching the printer clears
rewind history; state operations, rewind, fast-forward, frame advance
and CPU/memory debugging stay unavailable while attached. ROM
replacement resets the device protocol but preserves completed paper.
The preview receives immutable paper snapshots, retaining at most 32
images with a 4096-row bound per strip. The main thread presents them
in a floating viewport (or a separate compatibility SDL window); PNG
export uses the existing host
image writer on a background task. Neither preview nor export
enables tracing or changes quiet-path admission.

### Mobile Adapter GB

[`gb_mobile.cpp`](src/gb_mobile.cpp) implements a worker-owned external
serial endpoint for native CGB. SC writes and internal-clock exchange
callbacks feed a bounded packet parser one bit at a time; the existing
serial clock, speed selection and IRQ remain authoritative. An attachment
can exist without a cartridge; compatible native CGB startup binds it
through the same serial initialization, while incompatible startup detaches
it and flushes persistent EEPROM. Failed ROM preparation leaves it
attached. Closing a loaded cartridge or exiting (even without a cartridge)
detaches and flushes; compatible reset ends calls but retains attachment. The parser
handles sync, command/length fields, checksums, device/acknowledgment
bytes and reply retransmission. It caches the reply rather than
re-executing a command on a checksum-error retry. Master wait-byte
framing is accepted both for request acknowledgment and response footer;
a separate checksum verdict can follow the two filler transfers. TCP
DATA_END returns its socket ID. A bounded idle-frame timeout clears
incomplete sessions.
The complete 8-bit packet-body range (0–255 bytes) is supported;
a socket transfer reserves one byte for the slot, leaving up to 254
network bytes per request or response. The reserved header byte is
checksum-covered but not interpreted. Declared lengths above 255
are rejected before buffering any body bytes. Oversized UDP datagrams
are discarded rather than truncated into successful replies.

The virtual blue adapter exposes 256 bytes of configuration memory,
a synthetic dial-up profile, virtual ISP login/logout, DNS answers and
two TCP/UDP connection slots. Its default host transport deliberately
redirects guest destinations to a user-selected IPv4 address or hostname
(with an optional port override). For a hostname, the virtual ISP login
resolves and pins an IPv4 address for the attachment. Explicit direct
mode instead resolves the ASCII hostname of command 0x28 up to the
first NUL or declared length and honors the guest IPv4 address and port
from commands 0x23/0x25. Neither mode implements a real telephone network, PPP stack or original
service; no ISP credentials are forwarded. The OS resolver, not
guest-provided DNS-server fields, is authoritative.

Optional direct P2P calls use the existing adapter command and socket job
state machine, without requiring that ISP login succeed or even be
configured. A 12-digit number encodes four decimal IPv4 octets and dials
TCP port 1027. Incoming-call requests create a nonblocking IPv4 listener;
one accepted peer becomes socket slot 0. Call status, data, short
wait/retry, cancellation and hangup use the same frame polling. P2P-only
mode rejects ISP setup; P2P with ISP mode still permits the selected ISP
redirection/direct behavior. Listeners and peer sockets close on reset,
detach or session end. There is no relay, IPv6 P2P or extra scheduler.
The guest can choose a direct peer even in redirected ISP mode, so
enable this only for trusted ROMs and peers. The packet format follows
[Dan Docs](https://shonumi.github.io/dandocs.html) and the documented
[libmobile](https://github.com/REONTeam/libmobile) protocol behavior.

Socket creation, nonblocking connect, readiness polling, send and receive
run only from the completed-frame service hook. No host socket call is
made by the bit callback; bounded jobs return pending/idle bytes until a
response is ready. The shared [host resolver](src/host_lookup.cpp) keeps
numeric literals synchronous and performs getaddrinfo on a background
thread for DNS names, with at most four outstanding OS queries across
all links. Workers see only completed fixed-size address results;
abandoned lookups own their own data so cancellation never joins an OS
call or accesses destroyed guest state. Mobile Adapter DNS uses at most
120 attached guest frames; BGB/IR use their existing host connection
deadlines. DNS failure is a command error, not a physical detach.
BGB/IR try up to 16 distinct addresses in IPv4-first order, including
IPv6 candidates, and keep their original wire protocols. Listeners bind
explicit numeric address families; IPv6 listeners are IPv6-only. Transfer and connection timeouts advance in guest
frames and stop while paused. They are nominal, not measured physical
modem timings. No RTC calculations, DIV phases, quiet-interval admission
or existing BGB/IR packet formats are changed.

The frontend and core reject incompatible attached devices and
time-changing execution controls. Attaching clears rewind history;
detaching clears the serial callbacks and closes sockets. Every reset
ends the existing protocol session and closes the sockets. For an
explicit hardware power cycle, the worker captures the selected endpoint
before the ordinary cartridge shutdown and restores it after
`serial_init` and core startup, before any guest instruction executes.
A serial initialization while the adapter remains attached reinitializes
its protocol and immediately rebinds its serial callbacks, rather than
falling through to standalone serial monitor/console output. The physical adapter's
configuration memory is retained across the reset;
attachment is restored only in native CGB mode. Explicit ROM replacement
or close, and G-MMC1 reset-select, still disconnect the adapter.
External adapter memory, packet state and sockets are not serialized.
Offline save-state format and rewind payloads are unchanged. The UI
consumes worker-published status snapshots and never touches the sockets.

[`gb_mobile_profile.h`](src/gb_mobile_profile.h) defines the four
fixed-width EEPROM text fields and the storage format. The desktop
frontend passes a configuration-directory path to the worker at startup;
headless callers may omit it to retain process-only memory. The worker
loads a versioned `mobile-adapter.eeprom` (8-byte magic/version, 256 raw
EEPROM bytes, 4-byte little-endian FNV-1a checksum). The file checksum is
independent of the guest checksum at 0xBE–0xBF, so incomplete guest writes
are preserved exactly. Explicit offline profile edits update the guest
checksum, while Restore defaults replaces the entire EEPROM. Other
bytes are preserved during ordinary edits.

Guest 0x1A writes only update memory and a dirty flag; no filesystem
operations occur at the byte/bit callback or frame service hook.
Dirty data is flushed on offline lifecycle boundaries, after the existing
RTC shutdown checkpoint where applicable. Explicit edits commit only
after successful storage. A sibling temporary directory serializes
writers, and a comparison with the last loaded/saved image prevents stale
instances from replacing newer data. Corrupt or unreadable files are
reported without overwriting them. This is external peripheral storage:
no save-state, rewind, RTC, serial-clock, quiet-path or link-protocol
format changes are required.

The opt-in `GOODBOY_MOBILE_TRACE` diagnostics use a bounded, worker-owned
event ring and are flushed only after shutdown. Version 2 additionally
classifies response acknowledgments and observes POP3 TCP streams on
guest or redirected ports 110/1100. The independent observer matches
only allowlisted command verbs, response status and line framing;
it records cumulative multiline bytes (excluding the initial status
line, including the terminator), strict/non-CRLF dot termination and
unfinished responses on socket close. It handles fragmented/coalesced
streams without storing message text, parameters, credentials or raw
acknowledgment bytes. Unsupported authentication/TLS, unknown response
framing or queue overflow stops only the observer. It never changes
transport data, connection decisions or guest replies. A host-only
console observer records a payload-free event if standalone serial output
is emitted while the traced adapter is attached, and the first standalone
byte after each traced detach (monitor or console). The event records only the attachment
state, not the byte. The observer survives serial initialization and
is removed when the trace ends. DNS outcomes, serial rebinding and
socket failure reasons are additional metadata; no hostnames, resolved
addresses or application bytes are recorded. No serial clocks, IRQs,
hardware state, save-state fields or quiet intervals are altered.

The desktop serial monitor installs a worker-owned host output callback at
the existing standalone serial output gate. Its bounded 64 KiB log is
independent of guest state and survives guest resets; headless callers
without the callback retain console output. Attached devices use the
existing suppression gate. Neither clearing the log nor reading its host
snapshot changes serial transfer, IRQ or clock scheduling.

### Network infrared

[`link_ir.cpp`](src/link_ir.cpp) is an independent worker-owned TCP
transport. It does not install serial callbacks or modify BGB packets.
An IR session requires a native CGB RP port or a HuC1/HuC3 cartridge.
The frontend excludes other attached link devices and time-changing
execution controls, and clears rewind history before connecting. Close
the transport before replacing/resetting hardware. No host socket,
queue, epoch or watermark is part of a save state.

Each endpoint establishes a local origin at the TCP handshake, in
8,388,608 Hz master periods (including on DMG cartridge IR). The
version-1 wire format is a fixed 12-byte record: type, value, ASCII
`I`, version byte 1, and an unsigned little-endian 64-bit timestamp.
Types are HELLO (1, initial LED in bit 0, local pause in bit 1, tick 0),
PROGRESS (2, value 0), EDGE (3, value 0/1), and PAUSE (4, value 0/1,
tick 0). The LED is the OR of the local hardware transmitters. TCP
ordering and strictly advancing exclusive progress watermarks guarantee
that no subsequently received edge precedes a published watermark.

At a CGB RP access, cartridge optical access, or completed frame, each
side publishes guest progress before waiting for a peer watermark that
covers the timestamp being sampled. Incoming edges are delivered at
their guest timestamp plus 64 master periods (a nominal 7.6 microsecond
virtual propagation delay). The native receiver settles at the edge's
actual virtual arrival time, not the time the socket was serviced;
cartridge IR remains digital. This lookahead permits simultaneous
polling without requiring a network round trip on every guest clock.
Host delay never dispatches CPU, RTC or peripheral clocks. The existing
peer-wait RTC anchor and pause policy are used. Pause control records
are serviced during blocked reads and peer waits; cancelling the
session releases both optical inputs and clears transport queues.

With no IR session, no optical transport callbacks are installed.
Neither the per-clock scheduler nor quiet interval certificates
are changed. This protocol is explicitly separate from BGB and is not
wire-compatible with other emulators' network features.

## 10. Developing and changing the emulator

The architecture works because its boundaries are explicit. In
particular:

- Keep the same total guest clocks and defined observation ordering
  on every path. Do not tailor a clock position to the name of a
  test.
- Distinguish model, operating mode, CPU speed, clock domain and
  local signal polarity. A compatibility renderer still runs on CGB
  hardware.
- A quiet certificate needs a reason why every omitted transition or
  observation is irrelevant until its endpoint. Invalidate it on
  state changes and keep a correct detailed fallback.
- Only the subsystem that owns a latch, bus arbiter, calendar or
  persistent format should mutate that state. Derived caches can
  be optimized without moving their source of truth.
- Do not use host timing to change guest hardware clocks. The
  RTC is the explicit exception for user-selected battery-clock
  policies: use the common offline/divider arithmetic, never add
  extra CPU/PPU/APU/serial clocks or duplicate RTC contributions.
- Keep save states at completed frame boundaries. Serialize actual
  hardware fields, not host resources or derived quiet certificates.
  Rebuild derived state on load; change the payload schema version
  only when its serialized representation changes.
- Measure performance on representative game workloads and compare
  candidate guest results with the same model, clock budget and
  instrumentation. Debug rendering and tracing can disable some
  optimized paths.
- Keep hardware-reference accuracy distinct from differential stability.
  The 1.8.0 feature freeze passed the full Windows regression suite and
  reproduced all 10,608 pinned fixture observations and 120 paired
  quiet-path comparisons. Preserve the established 58,522-case local
  classification, including correct negatives. See [TESTING.md](TESTING.md#4-full-test-matrix)
  for result provenance, focused tests and earlier tagged documentation.
  These comparisons demonstrate regression stability, not perfect
  hardware accuracy. Version and documentation changes at feature freeze
  do not alter production C++ behavior.
- Keep release automation and redistributable fixtures isolated on the
  [release-infrastructure branch](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure).
  Its workflow checks out the selected production source tag separately,
  builds Windows x86/x64 and Linux amd64, and tests the fixture selection
  before attaching packages to a draft release. Do not copy test fixtures,
  workflow scripts or test-only instrumentation into the production tree.

The phase model, local quiet intervals and specialized fast paths
are complementary. A detailed boundary makes it possible to prove
where work is necessary — and where ordinary execution can safely
avoid it.


### Original Super Game Boy (SGB1)

SGB1 appends hardware ID 12 (request 13): existing DMG, CGB, SGB2 and
MGB IDs and serialized layouts remain unchanged. The `sgb` alias still
means SGB2. Explicit selection projects AF=$0100, BC=$0014, DE=$0000,
HL=$C060 and the normal SP/PC handoff, with the SGB boot I/O values
(inactive chime channel, unselected JOYP and header-dependent DIV seed).
The shared monochrome raster and RAM projection is approximate.
No firmware is loaded or executed. Both SGB models use the existing
header gate, JOYP command receiver, 256 × 224 composition and local
controller input; state/rewind reuse the existing SGB payload.

Both SGB revisions share [the cartridge-entry phase projection](src/sgb_boot.h).
Six startup packets transfer the 76 bytes at $0104–$014F with eight
zero-padding bytes in the last packet. The variable timing contribution
comes from each payload bit and its packet's eight-bit additive checksum.
Each set bit shortens transmission by four T-clocks; the last LY poll
selects a phase in a 32-T-clock window. Fold the fixed packet identifiers
and overhead into the origin and use DIV internal phase $D842–$D85E
in four-T increments (the existing two-T alignment). This is constrained
by both Mooneye SGB startup-divider fixtures, not a full SNES handshake
or raster simulation. SGB1 and SGB2 both enter with JOYP=$FF and NR52=$F0.
The calculation runs only at reset, never during a guest clock window
or state restoration. Actual oscillator rates, timer edge logic, RTC,
quiet certificates and the state format are unchanged.


The original NTSC SGB clock is SNES oscillator / 5, represented by
4,295,454 integer Hz; all other model rates remain 4,194,304 Hz. The
scheduler, 70,224-dot frame, divider/peripheral apertures and quiet
certificates are unchanged. Only host conversion of guest frame
clocks to deadlines, recovery floor, intentional fast-forward,
rewind retention/playback, and SDL input PCM frequency are model-aware.
The mixer continues to produce 48 kHz nominal guest PCM; the SDL
stream interprets SGB1 PCM at 49,158 Hz and its queue controller uses
that rate. At normal speed this preserves the original higher pitch
rather than time-stretching the guest back to the standard rate.

The cartridge RTC's 32.768 kHz oscillator is independent of CPU speed.
Completed SGB1 guest clocks convert to the existing canonical divider
using integer division and a carried remainder. Wall-clock fast-forward,
paused/offline catch-up and existing battery format stay canonical.
HuC3 alarm timestamps are projected back into guest master ticks; its
MCU command service and speaker timing also use canonical crystal
coordinates projected onto guest ticks. The nominal four-crystal-period
service interval, tone duration and pitch thus do not accelerate with
SGB1; exact MCU firmware cadence and tone tempo remain unmeasured. The additional
sub-canonical remainder is serialized only in SGB1 RTC payloads and
honors the live/restored RTC policy. Battery saves preserve canonical
tick accuracy (less than one canonical tick can be lost when closing).

The original cartridge has no external link port: the worker/UI
prevent BGB or printer attachment, and loading SGB1 closes an existing
no-ROM listener and disconnects a preselected printer or Mobile Adapter.
IR compatibility rules are unchanged. Guest serial remains usable
for offline diagnostic serial-monitor or headless console output. SGB2 and other models retain
their existing link epochs and host pacing.

References: [Pan Docs, SGB detection](https://gbdev.io/pandocs/SGB_Unlocking.html),
[GB Complete Technical Reference, clocks](https://gekkio.fi/files/gb-docs/gbctr.pdf),
[Game Boy Clock Accuracy Challenge](https://github.com/jkotlinski/gbchrono),
[Super Game Boy hardware differences](https://consolemods.org/wiki/Game_Boy:Super_Game_Boy).


### Deterministic offline input movies

The movie is a host-owned source of logical input, not a guest device or
new clock. `core_on_frame()` calls the existing `core_apply_input()`
once at the already-accounted 70,224-oscillator-clock boundary. The
ordinary scheduler dispatches all CPU/peripheral clocks, including
`rtc_advance_clocks()`, exactly as before. The stream index and the
existing serialized `frame_clock_counter` produce a relative oscillator
timestamp (boundary index × 70,224 + boundary phase − captured initial
phase); this coordinate never drives emulation or advances the RTC.
SGB1 uses its existing physical oscillator rate; native CGB CPU double
speed does not change the movie clock unit.

Both recording and playback use the existing state archive and
`core_restore_payload(..., true)` at their initial instruction boundary.
Starting both with the same restored audio integration epoch avoids
host PCM segmentation-dependent analog rounding. This is the ordinary
save-state restoration, including the shared live RTC/fractional
divider and normal quiet-certificate invalidation/reacquisition, not
an alternative RTC or scheduler. Neither movie mode pays paused
wall-clock time. At each frame the same logical delivery calls apply
ordered joypad transitions (including press/release within a frame) or
the existing four SGB player masks. Physical input continues through the
normal mailbox during playback, but only updates host-held state;
the normal state-restore input resync reconciles that state on return.

MBC7 movies record the exact encoded 16-bit X/Y source values delivered
at this same boundary, not the host controller identity or asynchronous
sensor events. Playback supplies those values to the existing mapper
latch; the mapper still controls when it samples them. Camera movies
embed one immutable normalized 128 × 112 luminance image from a test
card or imported static image. Live webcam capture is excluded, and the
source is locked during recording/playback. Existing guest capture
deadlines, including an exposure already in progress, stay in the
guest payload; stopping playback restores the prior source and session.

The versioned, bounded, checksummed host archive stores ROM identity,
mapper/header type, model and compatibility, state schema and initial
payload, input boundaries and a final serialized guest-state hash.
GBMOVIE v1 remains the digital-only format; v2 adds four bytes per
MBC7 frame, and v3 adds the fixed 14,336-byte Camera source. Older v1 and v2 recordings remain readable by the current loader.
No movie state is serialized in save states, rewind, link packets or
persistent RTC files. Playback validates identity, timing and payload
before restoration. After the last input boundary, the ordinary CPU
dispatch completes before final state verification and manual pause.
The frontend excludes conflicting controls and external input sources.
Playback snapshots the original guest, including live SRAM and RTC,
and restores it on Stop or normal shutdown before the ordinary battery
save. A failed return restore protects battery files. No movie-specific
timing, RTC persistence, PPU/APU quiet or link transport path exists.

The host movie inspector parses and checksums supported v1–v3 archives
without starting playback, loads indexed input boundaries and embedded
Camera data, and computes duration from the recorded model oscillator.
Structural validation is not final-state verification: the latter still
requires playback through the worker with matching guest identity.
