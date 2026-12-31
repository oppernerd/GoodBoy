# GoodBoy

> **Development documentation:** You are reading the documentation for the `master` branch. For released versions, see the corresponding README: [1.5.0](https://github.com/oppernerd/GoodBoy/blob/1.5.0/README.md) · [1.4.0](https://github.com/oppernerd/GoodBoy/blob/1.4.0/README.md) · [1.3.0](https://github.com/oppernerd/GoodBoy/blob/1.3.0/README.md) · [1.2.0](https://github.com/oppernerd/GoodBoy/blob/1.2.0/README.md) · [1.1.0](https://github.com/oppernerd/GoodBoy/blob/1.1.0/README.md) · [1.0.0](https://github.com/oppernerd/GoodBoy/blob/1.0.0/README.md).

GoodBoy is a Game Boy and Game Boy Color emulator with Super Game Boy
enhancement support and an SDL3 and Dear
ImGui desktop interface. Open games through the native file chooser,
select a Game Boy hardware revision, play using a keyboard or gamepad,
use save states, fast-forward, rewind, deterministic input movies, CPU and memory debugging, and runtime
diagnostics, connect a link cable or infrared over the network, or attach a
virtual Game Boy Printer, use a Mobile Adapter GB replacement server,
take and export photos using a Game Boy Camera cartridge, or configure Game Genie
and GameShark cheats —
no command-line options are required for ordinary gameplay.

GoodBoy is written in C++20 and maintained by oppernerd, building on
[GoodBoy by TheDrudgerist](https://github.com/TheDrudgerist/GoodBoy).
Its clock-phase-based core aims to reproduce hardware behavior, not
just match another emulator.

[Getting started](#getting-started) · [Using GoodBoy](#using-goodboy) ·
[Controls](#controls) · [Link play](#linking-two-emulators) ·
[Configuration](#configuration) · [Building from source](#building-with-cmake) ·
[Accuracy and testing](#accuracy-and-testing) · [Architecture](ARCHITECTURE.md) ·
[Command-line options](#command-line-options) · [Development roadmap](ROADMAP.md)

## Getting started

### Running a game

Download the appropriate package from [Releases](https://github.com/oppernerd/GoodBoy/releases).
On Windows, extract the complete x86 (32-bit) or x64 (64-bit) archive to
one directory and run `GoodBoy.exe`; keep the included SDL3 DLL beside it.
On Ubuntu 24.04 or a compatible amd64 distribution, use the `.deb` package (see
[Installing on Linux](#installing-on-linux)), or build for your distribution
using [CMake](#building-with-cmake).

1. Launch the GoodBoy application without arguments.
2. Select **File → Open ROM...** (Ctrl+O), or the opening screen's
   **Open ROM...** button, to choose a Game Boy cartridge. You can also
   drag a single ROM onto the main window or open it with GoodBoy from
   your file manager.
3. Play with your keyboard or a connected gamepad.
4. Close the ROM or exit normally to save battery-backed cartridge data.

The cartridge header selects the hardware model automatically by default.
Use the Emulation menu to select another revision or compatibility mode
for the next load or reset. ROMs can be opened, closed or changed without
restarting GoodBoy. No separate Nintendo boot ROM is required: GoodBoy
recreates the selected model's firmware handoff rather than displaying
the animated boot sequence.

#### Desktop menus and status

| Menu | Controls |
| --- | --- |
| File | Open ROM (Ctrl+O), up to eight persistent recent ROMs, save screenshot (F12), close ROM, exit |
| Emulation | Pause/resume (F5), fast-forward (Tab), frame advance (F6), rewind (F7), nine save-state slots (F2/F3, Ctrl+1–9), input movie recording/playback, reset (F8), hardware/compatibility for next load/reset; Game Genie / GameShark cheats |
| Link | Listen, connect, disconnect, cancel listen and cancel reconnect; connect a Game Boy Printer and open its preview; connect two loaded IR-capable games via infrared; configure or attach a Mobile Adapter GB to a replacement server |
| View | Fullscreen (F11), 2×–6× window presets, auto-hide menu/status bars, DMG palettes, Super Game Boy border toggle, CPU debugger, memory viewer, independent PPU/APU diagnostics, Game Boy Camera input when a camera cartridge is loaded; Game Boy Camera album (including standalone saves) |
| Audio | Volume and mute |
| Settings | Preferences for display, input, hotkeys, audio, RTC and host timing, toast notifications and Windows file associations |
| Help | About GoodBoy, version and credits |

The LCD remains native 160 × 144, with nearest-neighbor sampling and
aspect-preserving scaling to the available drawable area. Window presets
set the initial size rather than limiting the LCD to integer multiples.
Unused space is black; the cursor automatically hides after inactivity.
The status bar reports hardware, CPU speed, run/link state and the
selected save-state slot. A locally initiated serial transfer also reports
the most recent
request-to-reply latency, including remote processing and socket delivery.
This is **not a pure network RTT**; BGB has no standalone echo/ping packet,
and a passive-only endpoint has no such round-trip measurement.

Changing the model or compatibility menu selection is not a live hardware
mutation: it applies on the next ROM load or reset. Reset uses GoodBoy's
normal save/close/load/start lifecycle and restores the selected post-boot
state. It ends ordinary link sessions; the Mobile Adapter is the exception:
resetting into native CGB retains the attachment and EEPROM but closes its
sockets and restarts its protocol session. Command-line or menu BGB link
settings may establish a connection before loading a ROM; the first load
retains that link. Replacing an existing game ends its session.
The native file picker can be cancelled without closing the current game.
An invalid replacement path is rejected before the existing game is stopped.

#### Choosing the hardware model

When no model is specified, GoodBoy reads the cartridge header (byte
`0x0143`). A cartridge advertising CGB support normally starts in native
CGB-C mode; a DMG cartridge starts on DMG-B hardware. The extension
`.gb` or `.gbc` does not determine the model.

Use **Emulation → Hardware for next load/reset** to select Automatic,
DMG-0/A/B/C, MGB (Game Boy Pocket), CGB-0/A/B/C/D/E, SGB1 or SGB2. Use **Compatibility for next load/reset**
to choose **Automatic**, **Force CGB compatibility**, or **Force DMG
identity**. Load a ROM or select **Reset / power cycle** to apply the
selection.

For a dual-mode cartridge, selecting DMG-B uses genuine monochrome
Game Boy hardware. Select DMG-0, A, B or C to reproduce a particular
physical revision.
DMG-C includes revision-selected OAM overlap and first-pixel BGP timing (14/14 matching AGE tests).
DMG-0 starts with its own CPU, divider, VBlank, logo and APU boot
projection. The DMG timing core remains shared. DMG-C behavior is
constrained by its hardware test references; DMG-A otherwise retains
the established DMG timing path.

Select **MGB (Game Boy Pocket)** for the Pocket's physical monochrome
model, or start with `GoodBoy -rom "game.gb" -model mgb`. MGB uses
the later DMG cartridge-entry state with its own accumulator identity
(`A=0xFF`), checksum-dependent flags and the standard 4,194,304 Hz
clock. It uses the shared DMG timing core, not CGB compatibility or
SGB2 mode. No boot firmware is required or executed. For a Pocket-like
display, choose **View → DMG palette → Grayscale**; this host palette
does not affect the emulated hardware, and the saved palette preference
is not changed by selecting MGB. LCD response and undocumented
MGB-specific behavior are not separately modeled; MGB does not imply
a distinct Game Boy Light model.

The two compatibility overrides retain CGB hardware but disable native
CGB operation. **Force CGB compatibility** preserves the usual CGB boot
identity (`A=0x11`); **Force DMG identity** sets the cartridge-entry
accumulator to `0x01` so software that
checks it can select its DMG code path. They do not change the remaining
CGB post-boot state to that of a DMG. Both overrides use the same
automatic title-dependent CGB colorization; choose a physical DMG model
for monochrome output. For ordinary cartridges, leave **Automatic**
selected.

CGB-only games may fail when forced to run in compatibility mode or on
DMG hardware. A dual-mode game can also choose CGB-specific code based on
the boot identity even if the native hardware features are disabled;
**Force DMG identity** is useful when that happens.

Use ROMs you are entitled to use. Games are not included with the emulator.
Open the actual cartridge ROM, not its battery save, RTC file or save state.
GoodBoy checks for a recognizable cartridge header without requiring a
perfect boot header or an exact declared ROM size. For deliberately malformed
diagnostic ROMs, the command-line option `-allow-invalid-header` bypasses
this header check, but not the save-file protections.

When applicable, GoodBoy stores battery-backed RAM or MBC7 EEPROM in a `.sav` file and
MBC3/MBC30, HuC3 or TAMA5 clock state in a `.rtc` file alongside the ROM.
The SRAM/EEPROM filename replaces the ROM extension (e.g. `game.sav`);
RTC filenames retain the full ROM filename (e.g. `game.gb.rtc` or
`game.gbc.rtc`).
All RTCs read and write this filename exclusively and use the shared
GBR v3 format. The original 31-byte clock record holds mapper-specific
clock registers and the original timestamp/fractional fields. HuC3 additionally
stores its actual RTC alarm registers; TAMA5 stores the remaining TC8521
register pages. No derived registers or transient MCU state are saved. The cartridge `.sav` file
remains a raw SRAM or EEPROM dump, with no RTC data appended. MBC6 and Nintendo Power GB Memory also
store their writable flash in a separate `.flash` sidecar (e.g.
`game.gb.flash`, or `.flash.inferred` for generated GB Memory maps).
Cheat lists use a separate ROM-specific `.cheats` sidecar, while the
Mobile Adapter has its own configuration-directory EEPROM file. Back up
battery saves, RTC, flash, the genuine GB Memory map where available, and
any other sidecars before upgrading. Save-state compatibility between
releases is not guaranteed. Use separate ROM directories for simultaneous
emulator instances if cartridges save persistent data, to avoid competing
writes.

## Using GoodBoy

### Display and audio

Choose **View → Fullscreen** (F11) to enter or leave fullscreen, or a
2×–6× window preset to set the window size. Resize the window freely:
the game always fits the available drawable area without stretching
its 160:144 aspect ratio. Black borders absorb leftover space; noninteger
scales are supported. **View → Auto-hide menu and status bars** lets
the image use the full area while playing. Move the pointer near the
top or bottom edge to reveal the corresponding bar; the image does not
resize on reveal. The cursor also hides after inactivity independently
of this setting.

Choose **View → DMG palette** for Original, Classic green, Grayscale,
Warm amber or Cool blue on physical DMG models. Native CGB and CGB compatibility
colors are not changed by this preference. Use the **Audio** menu to
adjust volume or mute the entire output. Window and output preferences
persist; exact windowed dimensions can also be set in Preferences.
GoodBoy also remembers the last normal desktop position and maximized
state of the main window on exit. Fullscreen and maximized dimensions
do not replace the remembered normal window rectangle. On Wayland,
window placement is controlled by the compositor.

SDL_GPU is used by default, with SDL_Renderer as a compatibility fallback
when GPU initialization or the required platform viewport support is
unavailable. On Wayland, GoodBoy uses the compatibility path. The current
renderer and driver are shown in **Help → About GoodBoy...**. If necessary,
launch with `--sdl-renderer` to choose the fallback explicitly.

### Preferences and live input configuration

Open **Settings → Preferences...**. If a game is loaded, GoodBoy first
requests a pause (including notifying a connected BGB or infrared peer).
The settings are locked until the worker acknowledges that pause.
Choose a tab, make changes and press **Save** to apply and persist them;
**Cancel** discards the draft. Closing the dialog removes only its own
pause reason: a manually paused game or a peer's pause stays paused.

| Tab | What to configure |
| --- | --- |
| Display | Window size preset, custom windowed width/height, fullscreen, auto-hide bars, DMG palette and **Show toast notifications** |
| Audio | Volume (0–100%) and mute |
| Emulation | Catch-up overspeed, RTC pause/restore policy, shared fast-forward/rewind speed, rewind history, hold/toggle mode and fast-forward RTC policy |
| Keyboard | Game Boy and optional extended SGB keyboard bindings |
| Gamepad | Game Boy controller bindings, optional extended SGB controller, rumble strength and MBC7 motion axes |
| Hotkeys | Separate keyboard chords and gamepad controls for emulator actions |
| File associations (Windows) | Register or remove GoodBoy as a handler of Game Boy ROMs, or open Windows default apps |

For input or hotkey changes, choose **Set** to replace an action's
bindings or **Add** to keep existing bindings and capture another.
Press the desired key/chord, controller button or move an axis;
Esc cancels capture. Remove unwanted aliases with **Remove**. Hotkeys
have their own keyboard and gamepad tabs and can be entirely unbound.
Keyboard shortcuts match their modifiers exactly and take priority over
game keys when available. Choose unused gamepad controls for emulator
hotkeys; a control assigned to a Game Boy button cannot also be a
gamepad hotkey. Save applies the new bindings without restarting.
**Default keyboard bindings**, **Default gamepad bindings**, **Default
keyboard hotkeys** and **Clear gamepad hotkeys** restore the corresponding
defaults. For manual file editing and legacy migration, see
[Configuration](#configuration).

### Pause, frame advance, fast-forward and rewind

- **Emulation → Pause / Resume** (F5) pauses or resumes gameplay.
  An established link synchronizes the local pause reason with the
  peer; a peer can also pause GoodBoy. Resume on the side that
  requested the pause if the other emulator is still waiting.
- **Emulation → Frame advance** (F6) runs one completed frame while
  manually paused, then remains paused. Disconnect BGB, infrared or the
  printer and cancel pending listen/reconnect operations first. The APU proceeds
  normally in guest time but the step is not played through speakers.
- **Emulation → Fast-forward** (hold Tab by default) accelerates
  ordinary offline gameplay while muting audio. Set **Fast-forward / rewind
  speed** (2×–16×) under Preferences → Emulation, or enable
  **Toggle fast-forward instead of holding** to press the shortcut
  once to start and again to stop. The menu can also toggle it.
  A running ROM and fully disconnected link are required.
  Pause, focus loss and session/transport changes stop acceleration.
- **Emulation → Rewind** (hold F7 by default) restores earlier
  completed frames. First set **Rewind history (seconds)** under
  Preferences → Emulation (0 disables capture, up to 30 seconds).
  History is held only in RAM, with a 128 MiB snapshot-buffer limit;
  large cartridges may retain less than the requested duration.
  Rewind uses the same 2×–16× speed as fast-forward: each nominal
  Game Boy frame interval restores a snapshot that many frames earlier
  (or the oldest available frame). Release the hotkey
  to continue from that point, or toggle Rewind in the menu. Rewinding
  from a manual pause leaves the emulator paused.
  Holding rewind at the oldest frame never runs the game forward.
  Audio is muted during rewind. Link sessions and fast-forward cannot
  run concurrently with rewind. Capturing history continues during
  offline fast-forward, but stop fast-forward before rewinding. Rewind
  also works while manually paused. History is discarded on reset, ROM
  replacement, state load, a link-session attempt, a changed RAM byte in
  the memory viewer or a partial-frame debugger stop/step. Rewinding can
  restore older in-game SRAM/EEPROM, just like loading a save state.

**Maximum host catch-up overspeed** is different from intentional
fast-forward. It permits temporary recovery after a late host frame:
15 (default) means up to 115% of nominal speed, and 0 disables overspeed.
The quick slider covers 0–100; enter a larger nonnegative whole number
in **Overspeed (%)** if desired. Audio and link synchronization limits
still apply.

### Deterministic input movies (1.6.0 development)

An input movie is an offline recording of guest joypad changes, not a
video or a save-state slot. It contains the initial guest state (including
the live cartridge RTC and SRAM), model/mode and ROM identity, the ordered
logical input changes at the normal guest-frame boundary, and a final
guest-state checksum. SGB movies include all four controller masks.
The file contains game data; share it only if you intend to share that
initial state.

1. Load a supported ROM at normal speed with all link devices disconnected.
   Disable cheats, armed CPU/memory breakpoints and instruction tracing.
   In Preferences → Emulation, turn off **Keep RTC running while paused**.
2. Select **Emulation → Input movie → Start recording...** and choose a
   new `.gbmovie` filename. Recording starts at the completed guest
   boundary after the chooser returns. If paused, resume with F5.
3. Play normally. Pause/resume is allowed; paused wall time adds no guest
   clock or input timestamp. Use **Stop and save recording** to write the
   file. Existing files are never overwritten.
4. To replay, load the same ROM and select the same hardware and
   compatibility mode, then choose **Play recording...**. The initial
   guest state and RTC phase are restored through the ordinary state
   restoration code. Live keyboard/gamepad input is ignored by the
   guest during playback.
5. The final complete CPU dispatch pauses automatically. A verified
   movie shows **Playback verified**; a clock or final-state mismatch
   shows a failure instead. Review the final frame, then select
   **Stop playback / return**. The pre-playback guest state (including
   SRAM and live RTC) is restored and remains paused until resumed.
   Playback time does not elapse on that original session's RTC.

Movies are buffered in memory until stopped; stop explicitly before
quitting. A recording that exceeds the bounded format (1,000,000 frame
boundaries, 4,096 logical transitions per boundary or 64 MiB archive)
fails rather than silently truncating. A failed file write is reported;
the recording is not a substitute for a battery backup. The format is
versioned separately from save states. Identical replay is intended for
the same compatible GoodBoy build; unsupported schemas, wrong ROMs or
models and damaged input archives are rejected.

While a movie is active, reset/ROM replacement, save-state operations,
rewind capture/restore, fast-forward, frame/instruction stepping,
debugger changes, cheat edits, Preferences and link attachment are
unavailable. The rewind history is cleared when entering and leaving
movie mode, since it is a separate host timeline. Ordinary save-state,
rewind, RTC, serial and quiet-clock behavior is unchanged outside movie
sessions. Live Camera, MBC7 motion and MBC6/GB Memory writable-flash
cartridges are excluded from this first offline format. Playback is a
temporary session; closing GoodBoy restores the original guest state
before saving battery data, rather than committing the playback SRAM
or RTC.

### Cheats

Open **Emulation → Cheats...** after loading a ROM. Enter a code (and optionally
a description), add it to the list, and select **Enable cheats for this session**.
Individual codes can be enabled, edited or removed. Up to 128 codes are stored
in a ROM-specific sidecar (for example, `game.gb.cheats`); the ROM itself is
never modified. Descriptions and individual enable flags persist, but the
master switch is always off after loading or resetting a cartridge.

- **Game Genie:** six or nine hexadecimal digits (with or without the usual
  hyphens). Six-digit codes substitute a ROM read; nine-digit codes also
  compare the original mapped ROM byte. The last matching enabled code wins.
  CPU and DMA ROM reads see substitutions; the memory debugger shows the
  original bytes. Writable flash-backed ROM windows are not patched.
- **GameShark:** eight hexadecimal digits. Type `01` freezes a byte in ordinary
  mapped cartridge RAM, WRAM (including its echo) or HRAM. Types `80`–`8F`
  select a physical ordinary cartridge RAM bank; types `90`–`97` select
  native CGB WRAM banks (bank zero aliases bank one). Writes to unavailable
  banks, RTC/device registers, flash, camera registers, VRAM, OAM and I/O are
  not supported. Special cartridge RAM devices (including MBC6, MBC7,
  TAMA5 and GB Memory) are not eligible for cartridge RAM freezes.
  Enabled freezes are applied once per completed emulated frame, including
  frame advance and fast-forward, without injecting bus cycles.

Cheat configuration is a host setting, not part of save states or rewind
snapshots. Loading a state or rewinding restores the original saved guest
state; freezes resume on the next completed forward frame. Changing the
effective cheat rules clears rewind history to avoid mixing incompatible
timelines. Editing cheats requires normal speed, no rewind and a completely
disconnected link; disable the master switch before attaching any link
device (including infrared, printer or Mobile Adapter) or starting a link
session. With cheats disabled, normal emulation and timing are unchanged.

Cheats may alter guest battery-backed RAM and influence game logic, so
back up important saves. Disabling a code does not undo its previous writes.
These supported formats are documented in [Pan Docs](https://gbdev.io/pandocs/Shark_Cheats.html)
and the [Game Boy EnHacklopedia](https://doc.kodewerx.org/hacking_gb.html).

### Battery RTC and save-state behavior

Under **Settings → Preferences... → Emulation**, select how the
cartridge's battery clock behaves:

| Setting | Default | When to change it |
| --- | --- | --- |
| Keep RTC running while paused | Off | Enable to keep a clock-based game synchronized through idle pauses, using offline-style catch-up. Leave off for deterministic stepping. |
| RTC follows fast-forward speed | On | Disable if you want the RTC to advance at normal real-time speed while the game runs faster. |
| Restore RTC when loading or rewinding | Off | Enable if state load or rewind should restore the saved live calendar and divider instead of keeping the current battery clock. |

With the default pause policy, idle time does not advance the RTC,
but executed frames do. When paused catch-up is enabled, elapsed idle
time is settled at resume and other clock synchronization boundaries.
Normal battery-backed RTC load/save and offline progression remain in
use whichever settings are chosen.

By default, rewind retains the live RTC and uses the existing offline
catch-up for time spent rewinding during gameplay. When rewinding from
a manual pause, the configured pause policy still applies. Opt in to
restoring the RTC if you explicitly want historical battery-clock time.
The guest latch is restored in either case.

### Save and load states

1. Ensure the ROM is running or paused and all link devices are completely
   disconnected (including the printer, infrared and any pending BGB
   listener or reconnect).
2. Choose **Emulation → Save states → Slot 1–9**, or Ctrl+1–9.
   The current slot is shown in the status bar; **Next slot** and
   **Previous slot** can also be assigned hotkeys.
3. Press **F2** (**Save state**) to save the selected slot. Saving
   replaces that slot, not the other eight. Capture occurs at a
   completed emulation-frame boundary.
4. Press **F3** (**Load state**) to restore it. Use the same ROM bytes,
   hardware model and compatibility selection as when saving. An
   empty or incompatible slot reports an error.

All nine slots share one archive beside the ROM, e.g.
`game.gb.state` for `game.gb`. Copy that archive to back up all
slots. It is separate from the game's `.sav` and `.rtc` files and
does not replace in-game saving. A loaded state restores cartridge
RAM/EEPROM in memory, which may be saved to the battery file later
during normal shutdown. Back up important battery saves separately.
The live RTC is preserved by default (the saved guest latch is restored);
use the RTC rewind preference if you explicitly want historical time.
Save-state format compatibility across future releases is not guaranteed.

### Screenshots and notifications

Use **File → Save screenshot** (F12) to capture the displayed game
area, including its current palette and scaled drawable dimensions.
The PNG contains just the LCD, without interface bars, black borders
or diagnostic windows. Capture works during play or pause once a
frame is available, and does not advance the guest or pause the link.

The image is written alongside the ROM, e.g.
`game.gbc.screenshot-0001.png`. GoodBoy finds an unused numbered
filename, never overwriting an existing screenshot. A toast displays
the saved filename; errors are reported separately. Pause/resume,
state slot changes and successful state operations also display
notifications. To disable transient notices, uncheck **Show toast
notifications** in Preferences → Display. This does not suppress errors.

### CPU debugger

Open **View → CPU debugger** to inspect PC, SP, AF, BC, DE, HL,
flags, IME, IF/IE and CPU execution state in an independent debugger window.
The viewer updates at safe scheduler boundaries. Enter a 16-bit hexadecimal CPU address and click
**Add**, or use **Add PC** to set a breakpoint at the displayed address.
Up to 64 breakpoints can be removed individually or cleared together;
use **Prev** / **Next** or the mouse wheel to browse them.
Plain addresses refer to the current CPU address space (all mapped banks).
The sorted breakpoint list also accepts explicitly bank-qualified entries.

The disassembly on the right follows the PC by default and shows
mapped bank, instruction address, raw bytes and decoded operands. Click an
instruction row to toggle its address breakpoint. The green marker
identifies the current PC; the red **B** marks an armed breakpoint.
Enter a hexadecimal address in the existing address field and click
**Go to input** to inspect another location. Use **Next** / **Prev**
or scroll over the disassembly to browse previously visited pages;
**Follow PC** returns to the current execution location.

Disassembly reads the currently mapped backing storage without guest
bus accesses. Dynamic I/O, cartridge-device registers and unmapped
memory are displayed as unknown bytes (`??`); transient DMA/PPU
access restrictions and prefetched opcodes are not simulated by the
linear disassembler. Plain breakpoints match CPU addresses across all
banks; bank-qualified breakpoints match only when that bank is mapped.

A breakpoint pauses before its next CPU dispatch. **Resume** permits
that stopped boundary to execute once; **Step instruction** executes
one CPU dispatch while remaining manually paused and silencing host
audio. An IRQ, HALT/STOP or speed-switch slice can advance hardware
without retiring an instruction. Breakpoints do not interrupt a
hardware bus cycle.

Breakpoints are active only with the debugger window open, during normal-speed
offline execution. Closing the debugger keeps the list and any manual
pause; reset retains the list, but closing or replacing the ROM clears
it. Frame advance ignores breakpoints. A partial-frame breakpoint or
instruction step clears rewind history; disk save states still require
a completed frame (use frame advance if necessary). Instruction steps
respect the existing paused RTC policy. CPU debugging is suspended
during any link session, fast-forward or rewind.

#### Symbols and instruction traces

In the ImGui CPU debugger, enter the path to a user-provided RGBDS-style
`.sym` file in **Symbol file**, then click **Load .sym**. For example:

```text
00:0150 EntryPoint
01:4000 Update
02:4000 OtherBank
00:C000 Counter
```

Names are shown next to matching instructions and bank-specific
breakpoints. Enter a label, a hexadecimal address, or a hexadecimal
`BANK:ADDR` coordinate in the second field. **Add symbol/bank BP**
creates the corresponding breakpoint; **Go (mapped)** moves the
disassembly to that CPU address without switching the mapper. **Clear
symbols** unloads the index. The file is optional, read-only, limited to
8 MiB and 100,000 entries; malformed files leave the previous symbols
intact. Aliases at one location are accepted; a duplicated name at
different coordinates cannot be resolved as a name. Bank numbers use
the memory viewer's existing mapper conventions (including MBC6's
8 KiB windows). Symbols and breakpoints are session-local and survive
a reset of the same ROM, but not closing or replacing it.

**Start new trace** captures at most 65,536 retired instructions on
normal-speed offline execution, including explicit instruction steps.
It starts empty and replaces any prior stopped capture. **Stop trace**
freezes the capture; reaching the limit stops it automatically.
**Export trace** writes a numbered, non-overwriting text file beside
the ROM, e.g. `game.gb.instruction-trace-0001.txt`. The file includes
the observed bank/address, fetched bytes, mnemonic, post-instruction
AF/BC/DE/HL/SP/PC and any matching label. The symbol index in use at
capture start is retained with that trace. HALT idle, discarded
interrupt fetches and peripheral traffic do not invent instruction
rows; a previously retained DMA/STOP opcode is marked with an unknown
source bank. The mnemonic is a linear decoding of the sampled bytes,
while the reported next PC is the actual register value.

Tracing is off by default and never writes a file unless explicitly
exported. Pausing or hitting a breakpoint allows further stepping or
resuming the same capture. Closing the debugger, reaching the limit,
resetting, loading a state, entering rewind/fast-forward, opening
preferences, changing RAM/cheats, frame advance or starting a link
ends the capture so unrelated execution is not silently joined.
Export a stopped trace before closing/replacing its ROM. Debugger
controls remain suspended during active links, including Printer,
infrared and Mobile Adapter. The legacy non-ImGui canvas retains the
original address controls and bank-aware breakpoint removal; symbol
loading, trace export and the watchpoint list require the normal ImGui
viewer (SDL_GPU or compatible renderer).

### Memory viewer

Open **View → Memory viewer** for a separate hex/ASCII window. Pause
emulation manually (or hit a CPU breakpoint) to inspect the currently
mapped CPU address space. Enter a hexadecimal address and click **Go**
(or press Enter); **Prev**, **Next** and the mouse wheel browse 256-byte
pages. **Go to PC** jumps to the current CPU program counter, selects
its byte and restores the mapped CPU view; the PC is shown in green.
Click a hex or ASCII cell to select it, enter a hex byte in
**Value**, then click **Apply** or press Enter.

For banked regions, enter a hexadecimal bank number and click **Select**
(or press Enter), or use **−** / **+** to browse the available banks.
This selects physical ROM, SRAM, VRAM or WRAM for inspection without
changing the CPU's mapped bank, which is displayed separately. **Mapped**
returns to the CPU's current mapping. Physical selection is retained
while browsing the same address region; changing regions returns to
mapped mode. The switchable CGB WRAM banks are viewed at $D000–$DFFF
(or $F000–$FDFF); $C000–$CFFF is bank zero.

White bytes are editable backing RAM (VRAM, cartridge RAM, WRAM/echo,
OAM and HRAM); gray bytes are read-only or unavailable. Mapped mode
respects cartridge RAM enable and device selection. Explicit SRAM
bank mode accesses the actual RAM even if it is disabled or a device
is mapped in its place. ROM, IE, live I/O and
cartridge-device registers cannot be edited; unavailable bytes appear
as `??`. Edits do not emulate CPU bus transactions or alter already
latched pixels or instructions. Changed bytes clear rewind history;
edits to battery-backed SRAM are included in normal cartridge saves.
The viewer is suspended during link sessions, fast-forward, rewind and
modal dialogs. Closing it does not resume emulation.

#### Memory read/write breakpoints

While paused, select any CPU address (including ROM or protected I/O)
and toggle **Read BP**, **Write BP**, or both. Cyan and red underlines
mark the read and write breakpoints in the current bank scope. In
**Mapped** mode a breakpoint matches that CPU address in any bank;
in physical bank mode it also requires that bank to be mapped at
the time of access. Up to 64 address/bank entries are supported.

Resume emulation to arm the breakpoints. A matching CPU read sample
(including opcode/operand reads) or issued CPU write stops after the
current CPU dispatch, without interrupting an instruction or bus cycle.
Write breakpoints report the issued byte even if hardware blocks the
write or the byte does not change. The viewer jumps to the watched
address and reports the access, byte and dispatch PC. A debugger
peek/edit, autonomous DMA or internal peripheral storage access does
not trigger a breakpoint. Toggle the same control to remove it,
or use **Clear all**. The ImGui viewer lists watchpoints from every page
and bank in sorted order. Use **Go** to inspect a listed address and
bank without changing the mapper, or **Remove** to delete that exact
entry even if it is on another page.

Memory breakpoints are active only with the memory viewer open during
normal-speed offline execution. Closing it disarms but retains the
list; reset retains it, and closing or replacing the ROM clears it.
Frame advance and single stepping ignore memory breakpoints, as do
fast-forward, rewind and link sessions. A partial-frame stop clears
rewind history; no breakpoint data is stored in save states.

### PPU and APU diagnostics

Open **View → PPU diagnostics** and/or **View → APU diagnostics** to
inspect rendering and sound in separate windows. Both can be visible
at the same time and can be closed independently.

The PPU, APU, CPU and memory windows use compact ImGui layouts. With
SDL_GPU they are independent floating windows sharing the main ImGui
context, with ImGui title bars. The SDL_Renderer fallback uses separate
native SDL windows with the same widget layouts; their decorations are
controlled by the window manager. Window positions are remembered across
sessions (where desktop placement is supported), but the viewers are not
reopened automatically. Preferences, About, network dialogs and the
printer preview do not have saved positions.

- **PPU:** the BG map includes a yellow viewport outline; the VRAM
  atlas shows tiles and representative game palettes on CGB hardware.
  Select **0** or **1** next to **VRAM bank** to inspect either CGB bank.
  The FIFO view highlights winning OBJ pixels and window sources, using
  the game's colors for native CGB BG. Three full-width graphs show
  the PPU mode per dot, STAT IRQ line/edges and scroll-register history.
- **APU:** inspect the two square channels, wave and noise, channel
  register status, raw waveforms and filtered stereo PCM. Click a
  channel's audible/muted button to isolate other channels. This is
  a monitor mute, not a guest channel-disable command; click again
  to restore its contribution. Closing APU diagnostics clears all
  channel monitor mutes.

Capture is enabled at runtime. Detailed instrumentation temporarily
disables affected quiet optimizations while its viewer is visible;
closing it lets those paths resume. For architecture and debugging
details see [runtime diagnostic instrumentation](ARCHITECTURE.md#runtime-diagnostic-instrumentation).

### Opening ROMs from the desktop

Besides the File menu's **Open ROM...** and persistent **Recent ROMs**
(up to eight, with **Clear recent ROMs**), drag a single cartridge
file onto the main window. Multiple-file drops are rejected, and an
invalid ROM does not replace the current game. From a terminal,
`GoodBoy "path/to/game.gbc"` is equivalent to the traditional
`-rom` option. Other command-line options remain available.

On Windows, open **Settings → Preferences... → File associations**,
click **Register GoodBoy**, then **Open Windows default apps** and
choose GoodBoy for `.gb` and `.gbc`. Registration is per-user and does
not require administrator rights; Windows controls the default handler.
**Remove GoodBoy registration** removes the application's registration.
These actions take effect immediately, independently of Save or Cancel.
Once associated, double-click a ROM in Explorer. The application and
associated ROM file types have separate icons. The executable's version
metadata and **Help → About GoodBoy...** identify the installed release.

On Linux, installing GoodBoy using CMake adds a native application launcher
and the Game Boy ROM file associations. Use **Open With → GoodBoy** in
your file manager, or choose GoodBoy as the default handler in your desktop
settings. See [Installing on Linux](#installing-on-linux).

### Controls

| Game Boy input | Keyboard | Gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad or left analog stick |
| A | A | South face button |
| B | S | East face button |
| Start | Enter | Start |
| Select | Space | Back |

Keyboard and gamepad inputs can be combined. Configure game controls and
emulator shortcuts independently in **Settings → Preferences**. Keyboard
shortcuts can use modifiers; gamepad shortcuts can use unused buttons or
signed axis directions.

| Emulator action | Default shortcut |
| --- | --- |
| Open ROM | Ctrl+O |
| Pause / resume | F5 |
| Frame advance | F6 |
| Rewind (hold) | F7 |
| Reset | F8 |
| Fullscreen | F11 |
| Screenshot | F12 |
| Save / load state | F2 / F3 |
| Select slot 1–9 | Ctrl+1–9 |
| Fast-forward | Tab |

Next/previous slot and mute can also be assigned a shortcut; gamepad
hotkeys are unbound by default. See [Preferences and live input
configuration](#preferences-and-live-input-configuration) for rebinding.

## Linking two emulators

Use the **Link** menu before or after loading a ROM in each emulator. GoodBoy's
BGB-compatible networked link works between two instances on the same
computer, across a local network, or with BGB.

### GoodBoy to GoodBoy on the same computer

1. Open two GoodBoy instances and load a link-compatible cartridge in
   each. Use separate ROM directories for battery-backed cartridges.
2. In the first instance, choose **Link → Listen...**, enter
   `127.0.0.1:8765`, and select **Listen**.
3. In the second instance, choose **Link → Connect...**, enter the same
   address, and select **Connect**.
4. Wait for the connected status before starting in-game multiplayer.
   Use **Link → Disconnect** when finished.

The listener can continue emulating while waiting for a peer. If a
connection is refused, check the address and port and connect again.
TCP listener/client roles are independent of the Game Boy's serial
clock roles. In Tetris, start the two-player option on one instance
while the other waits at the menu, then complete setup on both.

### Linking over a local network

Use a reachable address and a free TCP port (1–65535). In
**Listen...**, enter a local IPv4 address or `0.0.0.0:8765` for all IPv4
interfaces. IPv6 literals use brackets, for example `[::1]:8765` for
loopback or `[::]:8765` for all IPv6 interfaces (IPv6 only).
In **Connect...**, enter the listener's actual address or a hostname,
such as `localhost:8765` or `gameboy.example.net:8765`. Hostnames use
the operating system's resolver; IPv4 candidates are tried before IPv6.
Interface-scoped IPv6 addresses are not supported. Allow the chosen port
through the listener's firewall if needed. Only expose the link on trusted
networks and to trusted peers.

### Linking with BGB

Either emulator may be the listener. Start its listener first, then use
the other application's connect option with the same address and port.
Wait for the connected status before starting in-game multiplayer.
Either side can request pause/resume; if one side still requests a pause,
the other must wait. GoodBoy also supports establishing the connection
before loading a cartridge. Frame advance, save states, fast-forward and
rewind require complete disconnection. See [Link setup and diagnostics](#link-setup-and-diagnostics) for optional
command-line setup and advanced controls.

### Game Boy Printer

Choose **Link → Connect Game Boy Printer** before using a game's print
feature. The printer can also be connected before opening a ROM, and
works in DMG and CGB modes. The preview opens in a separate window;
closing it does not disconnect the printer. Reopen it with **Link →
Printer preview**.

- Use the game's print menu to send an image. Completed paper appears
  automatically, including additional strips of a continuous print.
- Use **Prev** and **Next** to browse the most recent 32 paper images,
  and the mouse wheel to scroll long strips.
- **Save PNG** writes the selected paper at its native 160-pixel width
  beside the originating ROM (e.g. `game.gb.print-0001.png`), without
  overwriting existing files. **Clear** discards the preview history;
  previously exported files are not changed.
- Disconnect the printer via **Link → Disconnect printer** to use BGB
  or infrared networking, save states, rewind, fast-forward, frame advance
  or debugger execution controls.
  Ordinary pause/resume and the configured RTC pause policy still work.

Paper history is kept in memory, even after disconnecting or changing ROMs,
until cleared or GoodBoy exits. Export anything you want to keep. Thermal
density and paper movement time are approximations, not a physical printer
simulation.

### Mobile Adapter GB

The virtual blue Mobile Adapter GB supports native Game Boy Color games
that use the Japanese mobile network service, such as the Japanese
version of Pokémon Crystal. It does not recreate the original online
services: you need a compatible replacement server, running locally or
on another trusted machine.

1. Load a native CGB ROM and disconnect any existing link device.
2. Select **Link → Mobile Adapter GB → Connect...**.
3. Enter the replacement server's IPv4 address or hostname, for example
   `127.0.0.1` or `localhost` for a local REON server. An optional port,
   such as `localhost:8080`, overrides all guest-requested destination
   ports; without it the game chooses the port. Leave **Use guest DNS
   and destinations (direct mode)** unchecked for REON redirection.
4. Set the DION login ID, email address, SMTP and POP3 server names
   to match your replacement-service profile, if needed. Choose
   **Save & Connect** if you changed the fields, or **Connect** to use
   the existing EEPROM. The default login is `g000000000`.
5. For games that detect the adapter during startup (such as Pokémon
   Crystal), choose **Emulation → Reset / power cycle** after connecting.
   The adapter is available from the first instruction of the new boot.
6. Use the game's mobile connection feature. The virtual adapter provides
   a default dial-up profile and virtual ISP login. **Mobile online** in
   the status bar indicates that the guest has logged in to the virtual
   ISP; it does not guarantee that the replacement server is reachable.
7. Choose **Link → Mobile Adapter GB → Disconnect** when finished.

**Redirect mode (default):** all valid guest DNS requests and TCP/UDP
destinations are redirected to the explicitly selected IPv4 address.
When a hostname is entered, GoodBoy resolves it during the guest's first
ISP login and pins the IPv4 result for that attachment. Reset/reconnect
starts a new attachment. Guest-supplied DNS names are not sent to the
host resolver in redirect mode. An unavailable hostname reports a DNS
error without detaching the adapter; another guest login can retry.

**Direct mode (explicit opt-in):** enable the checkbox in the Connect
dialog to resolve guest DNS names using the operating system's IPv4
resolver and to honor guest TCP/UDP destination addresses and ports.
Use this only with a trusted ROM and DNS/hosts configuration: a game
can contact its originally requested services or other reachable IPv4
hosts. No port override applies. GoodBoy never automatically falls back
from redirect mode to direct mode; the choice is not saved across
new connections. The adapter protocol carries four-byte IPv4 addresses,
so IPv6 is available for BGB and IR connections, not Mobile Adapter.

In either mode the virtual ISP login does not contact a telephone network
or forward ISP credentials. A game may still send its own application
data to the contacted server; enter passwords in the game. The GoodBoy
dialog configures EEPROM fields, not application authentication. The
virtual ISP itself does not validate login credentials against a server.
Actual DNS queries use the host's configured resolver, not the DNS
server addresses in the adapter's EEPROM. DNS failures, invalid
destinations and connection errors leave the adapter attached; status
messages distinguish DNS resolution, connection and transfer failures.

Use **Link → Mobile Adapter GB → Configure...** when no link device is
attached to edit the profile independently of any ROM. The full 256-byte
adapter EEPROM (including guest-written data) is retained separately from
cartridge saves, in `mobile-adapter.eeprom` beside `goodboy.conf`: beside
the executable on Windows or in the GoodBoy XDG configuration directory
on Linux. Explicit profile saves are immediate; guest changes are saved
on disconnect, ROM close/replacement, power cycle or clean exit.
**Restore defaults** followed by **Save** (or **Save & Connect**) resets
the entire EEPROM. Cancel keeps the previous profile.

Keep this file private: guest software may store personal information in
the EEPROM. An unreadable or concurrently modified file is never silently
overwritten. If a damaged file is reported, back it up or rename it and
restart GoodBoy before saving a new profile. No server address, port or
direct-mode choice is saved by the dialog. Hostname resolution never
rewrites an existing EEPROM. If the configuration directory is unavailable,
the adapter continues to work with session-only memory.

The adapter cannot coexist with BGB, infrared or the printer. Save/load
state, rewind, fast-forward, frame advance and CPU/memory execution
debugging are unavailable while attached; ordinary pause/resume and the
configured RTC pause policy remain available. A hardware reset into
native CGB mode retains the selected adapter and configuration memory,
but closes all existing sockets and starts a fresh protocol session.
Closing or replacing the ROM, switching to non-native CGB hardware on
reset, or a G-MMC1 guest reset-select disconnects the adapter.

This is a guest protocol and network bridge, not a cellular/PPP or
original service emulator. Direct phone-to-phone calls, incoming calls,
and the GBA 32-bit transfer mode are not implemented. Commercial
game/service interoperability and modem timing are not yet fully validated.

#### REON and Mobile Trainer email compatibility

[REON](https://github.com/REONTeam/reon) can be used as a local replacement
service. Web browsing with Mobile Trainer and the Net de Get server
catalogue have been verified on Windows, as has sending and receiving
email with Mobile Trainer using the server-side correction below.

The REON Docker development setup using Inbucket 3.1.1 can store mail
without a standalone `Date:` header. Mobile Trainer may submit such mail
and subsequently hang on its animated message-checking screen when
receiving it, even after a successful POP3 `RETR` response. A timestamp
in a `Received:` header is not a substitute for the required `Date:`
field (see [RFC 5322, section 3.6](https://www.rfc-editor.org/rfc/rfc5322#section-3.6)).

For local testing, configure the mail server or an SMTP ingress relay to
insert a valid `Date:` header using the server's receipt time only when
that field is absent. Preserve existing dates, other headers, message
encoding and body bytes, and let the mail server calculate its POP3
message sizes from the corrected stored message. Back up or export any
existing affected messages before removing them from the test inbox:
normalizing new SMTP submissions does not repair previously stored mail.
With REON running locally, connect GoodBoy to `127.0.0.1` without a port
override so the game can select SMTP port 25 and POP3 port 110.

The missing-header failure was reproduced with a real Mobile Trainer
ROM and a controlled POP3 server; adding only `Date:` allowed the guest
to finish retrieval and issue `DELE` and `QUIT`. The SMTP ingress
correction was then verified with REON on Windows. This is a guest/mail
format compatibility issue, not an emulated RTC or link timing error.
GoodBoy intentionally does not rewrite SMTP or POP3 application data.

If a Nintendo-like handshake appears on the desktop console, it means
a raw serial byte reached the console-output path; it does not by itself
identify whether sockets, the protocol session or the physical adapter
were reset. To capture the distinction, start GoodBoy with a fresh
`GOODBOY_MOBILE_TRACE` output filename, reproduce the issue and exit.
In the metadata-only trace, look for `DETACH`, `ATTACH`, `RESET`,
`SERIAL_REBIND`, and `SERIAL_CONSOLE_OUTPUT while_attached=0/1`.
The observer records only the first detached console event per detach;
it never records raw serial bytes, names, credentials or email text.
`DNS_START` / `DNS_RESULT` distinguish resolver outcomes from socket
errors. Do not share private EEPROM files. A trace path must be unused;
unset the environment variable when finished.

### Super Game Boy

Select **Emulation → Hardware for next load/reset → SGB1** or **SGB2** and open an
SGB-enhanced ROM, or reset the currently loaded cartridge. From the
command line, use:

```sh
GoodBoy -rom "game.gb" -model sgb1  # Original Super Game Boy (NTSC)
GoodBoy -rom "game.gb" -model sgb2  # Super Game Boy 2
```

Both models use the monochrome timing core and the same command receiver.
SGB1 projects its own cartridge-entry registers and the original NTSC
4,295,454 Hz oscillator (about 61.17 Game Boy frames/s, 2.41% faster than
SGB2). Audio plays at the correspondingly higher pitch; the guest still
executes 70,224 T-clocks per frame. SGB2 keeps its normal 4,194,304 Hz
clock. Automatic hardware selection is unchanged: choose either model
explicitly even for a dual-mode CGB/SGB game. CGB-only cartridges are not supported in this mode.
The cartridge must advertise SGB support (header bytes `0146 = 03`
and `014B = 33`) to enable the SGB command receiver.

- Game-controlled RGB555 palettes and 8 × 8 screen-region attributes,
  as well as downloaded palettes and attribute files, are supported.
- Games can send custom 256 × 224 borders, including flipped 4bpp
  tiles, and can freeze or mask the Game Boy screen during transfers.
  **View → Super Game Boy border** toggles the border area for the
  current session. Window presets and screenshots use the visible
  image's aspect ratio and size; hiding the border crops to 160 × 144.
- Local multiplayer supports up to four SDL gamepads, assigned in
  connection order. The keyboard and first gamepad share player 1;
  subsequent gamepads control players 2–4 when the game requests them.
  Disconnecting a gamepad compacts that order. Existing input mappings
  are shared by all players.
- Save states and rewind retain the SGB command receiver, palettes,
  attribute/border memory, screen mask and retained LCD image. Use the
  same physical model when loading a state: SGB1 and SGB2 states cannot
  be loaded across models. Neither sockets nor
  host controller identities are serialized.
- Optional extended SGB controller support lets compatible ROMs (such as
  [Super Awakening](https://github.com/cphartman/super-awakening)) read
  X, Y, L and R as player 2's A, B, Left and Right, respectively.

#### Extended SGB controls

In **Settings → Preferences → Gamepad**, choose **Assign SNES extra buttons**
to bind X/Y/L/R to the north/west face buttons and left/right shoulders.
The **Extended SGB controller** checkbox on either input tab enables the mapping.
In the **Keyboard** tab, **Assign SGB extra keys** binds Q/W/E/R.
Each optional binding can be changed or removed; the extra bindings are
unassigned and the mode is disabled by default, preserving existing keymaps
and shortcuts. Assigned inputs cannot also be assigned to gamepad hotkeys;
resolve any existing conflicts before saving.

The extended mapping applies only in SGB1/SGB2 mode and uses the existing
guest multiplayer protocol (the ROM must request player 2). It is intended
for games that expect these extra inputs, not as a replacement for multiplayer.
If two or more physical gamepads are connected, their ordinary port assignments
take priority; unplug the additional controllers to use extended controls again.
There is no change to the original Game Boy A/B assignments. DMG/CGB modes
ignore the four extended actions. The SGB BIOS menu and arbitrary SNES
controller-remapping code are still not emulated.

This is command-level SGB support, not full SNES emulation. No SNES
or SGB BIOS is required or executed. SGB1 models NTSC guest cadence,
not PAL timing, SNES-side audio/executable code, BIOS menus, built-in
border art, SNES OBJ commands, exact ICD pulse/transfer timing or
SNES video refresh conversion. Both SGB revisions use a deterministic,
cartridge-header-dependent divider phase and the SGB startup JOYP/mixer
values. This models the timing contribution of the header packets without
running boot firmware. The monochrome raster/RAM residue remains approximate;
the original SNES startup handshake is not simulated.

The cartridge RTC retains its independent real-time rate, battery
format, pause/fast-forward options and live/restored state policy.
SGB1 has no physical external link port, so BGB cable and printer
attachment are unavailable only in SGB1 mode (including a pre-opened
listener or printer on load). The guest serial registers and diagnostic
console still work offline. SGB2-compatible serial link behavior is
unchanged; Mobile Adapter remains restricted to native CGB and IR uses
the existing cartridge/physical CGB rules.

### Game Boy Camera

Load your own Game Boy Camera or Pocket Camera ROM as usual. The camera
cartridge uses 128 KiB of battery-backed SRAM for its photo album; GoodBoy
writes it to the ordinary ROM-specific `.sav` file.

1. Choose **View → Game Boy Camera input** while the camera ROM is loaded.
   The built-in test card works without any camera hardware.
2. Choose **Load image...** to use a BMP (or PNG with SDL 3.4 or newer).
   GoodBoy center-crops the image to the camera's aspect ratio and converts
   it to grayscale.
3. For live input, choose **Find cameras**, then select an available camera.
   Any camera exposed by SDL as a compatible capture device can be used. Approve
   any operating-system camera permission request. The preview shows the
   current source, before the cartridge's exposure, edges and dithering.
4. Take a picture and save it from inside the camera game as on hardware.
   To print a photo, connect the virtual printer using the Link menu and
   use the in-game printing feature.

A host camera is never opened automatically. Closing the camera input window
stops live capture and returns to the test card. An imported image stays
selected until replaced, the ROM changes or the session ends. Sources
are not stored in the configuration or save states.

The camera's digital banking, registers, cartridge-clock capture delay,
threshold matrix and 2bpp output are emulated. Analog sensor response
and edge filtering are approximations, not calibrated against a physical
camera. Exposure uses the cartridge clock speed at capture start: a native
CGB double-speed capture needs twice the exposure register value for the
same simulated sensor response, as documented in [Pan Docs' Camera timing
notes](https://gbdev.io/pandocs/Gameboy_Camera.html#game-boy-camera-timings).
This does not change the capture deadline in guest CPU clocks. Loading or
rewinding an in-progress capture restores its original
latched picture and timing; a subsequent capture uses the current source.
The camera is independent of the link cable and RTC.

#### Export saved photographs

Choose **View → Game Boy Camera album**. This separate, read-only viewer
does not change your selected test card, image file or webcam.

- With a Camera ROM loaded, take and save a photo in the game and choose
  **Read current album** (normal speed, no attached link device). This
  reads a worker-owned copy of current SRAM, including photos not yet
  flushed to disk. Pause first if the game is still saving/editing a photo.
  Read again after taking or deleting photos. Cartridge replacement/reset,
  state loading and entering rewind invalidate the current-cartridge view.
- Alternatively, choose **Open save...** and select a raw 128 KiB Camera
  or Pocket Camera SRAM dump. No ROM needs to be loaded. This reads the
  file without changing it or importing it into a running cartridge.
- Select a photo from the album-ordered list. **Export selected PNG**
  saves the native 128 × 112 four-shade image, without LCD palette,
  bezel, scaling, owner information or other save metadata.
  **Export contact sheet** saves every active photo in album order,
  five per row at most, with white spacing and no interpolation.
- PNG files appear beside the source save, e.g.
  `Camera.sav.photo-01-0001.png` or
  `Camera.sav.photo-sheet-0001.png`. Existing files are never
  overwritten; repeat export picks a new suffix.

The viewer supports the retail 30-slot album layout, verifies the two
album index copies and uses the valid backup if the primary is invalid.
An invalid/unsupported save produces an error; if both valid copies
disagree, the primary is used with a warning. A valid empty album displays
zero photographs. Deleted/unused slots, the capture buffer, ROM-resident
demo photos, Game Face and custom homebrew layouts are not exported.
The viewer does not repair saves or recover deleted photos. No new
dependencies or guest save-state fields are introduced.

### Infrared communication

Load IR-capable games in two GoodBoy instances: native CGB mode for
the built-in optical port, or a HuC1/HuC3 cartridge for cartridge IR.

1. In one instance, choose **Link → Infrared → Listen...** and use
   `127.0.0.1:8766` for local play.
2. In the other instance, choose **Link → Infrared → Connect...** with
   the same address and port. For LAN play, listen on the host's numeric
   IPv4 or bracketed IPv6 address and connect to that address or its hostname.
3. Wait until both status bars say **IR connected**, then use the
   game's infrared communication feature. Do not select the ordinary
   serial link option.
4. Choose **Link → Infrared → Disconnect / cancel** to end a session.

The endpoints synchronize guest-timestamped optical transitions, not
serial bytes or host-frame LED samples. Native CGB and cartridge IR
share the virtual optical medium while retaining their separate receiver
models. The warmed CGB receiver now detects shorter pulses of the kind
specified for double-speed IR communication; cartridge IR remains digital. Pausing either instance
also pauses its peer, and the existing RTC pause setting applies.
BGB, the Game Boy Printer, the Mobile Adapter GB, fast-forward, rewind,
state operations and debugger execution controls cannot coexist with an IR session.
Disconnect before resetting or loading another cartridge.

Infrared uses a GoodBoy-specific TCP protocol, not the BGB cable
protocol. Other emulators require a compatible transport adapter.
The virtual propagation delay and optical envelope are nominal;
network latency can slow emulation during active IR exchanges.

See the companion [LINK-IR.md](LINK-IR.md) for the detailed infrared
network protocol, timestamp synchronization and interoperability
requirements.

## Features

| Subsystem | Support |
| --- | --- |
| Desktop frontend | SDL_GPU by default with SDL_Renderer fallback, independent ImGui diagnostic windows, native ROM picker, drag-and-drop, persistent recent ROMs and window placement, fullscreen, aspect-preserving scaling, DMG palettes, auto-hide chrome/cursor, notifications, About, Windows ROM file associations and Linux desktop/MIME icons |
| Playback controls | Linked pause/resume, offline frame advance, muted 2×–16× fast-forward, bounded in-memory 2×–16× rewind, screenshot capture, nine save-state slots and configurable RTC pause/restore/fast-forward policy |
| Diagnostics | CPU register inspection, disassembly, address breakpoints and instruction stepping; bank-selectable hex/ASCII memory viewer, paused RAM editing and read/write watchpoints; independent PPU/APU viewers with CGB VRAM bank selection, game palettes, highlighted FIFO sources and per-channel audio monitor mute |
| Input | Keyboard, SDL3 gamepads, optional custom controller database, live configurable bindings and emulator hotkeys, accelerometer and configurable analog-stick tilt for MBC7 |
| Serial | Internal and external clocks, serial IRQs, CGB fast serial and double-speed timing; networked link cable using the BGB protocol; Game Boy Printer with grayscale preview and PNG export; Mobile Adapter GB (virtual ISP, redirected or opt-in direct IPv4 TCP/UDP) |
| Hardware | SGB1 (NTSC) and SGB2 command-level modes; DMG-0/A/B/C and Game Boy Pocket (MGB) selection, DMG-0 launch-firmware handoff, shared DMG timing core; CGB-0/A/B/C/D/E selection, native Color and CGB compatibility modes, automatic ROM-header detection |
| Cartridges | ROM-only, ROM + RAM, MBC1 (including MBC1M multicarts), MBC2, MBC3, MBC30, MBC5, MBC6, MBC7, MMM01, HuC1, HuC3, TAMA5, TPP1 1.0, Nintendo Power GB Memory (G-MMC1), and Game Boy Camera (type 0xFC) |
| Persistence | Battery-backed cartridge RAM, serial EEPROM, versioned persistent RTC state (MBC3/MBC30, HuC3 and TAMA5), ROM-specific nine-slot save-state archive with hardware-model validation |
| Rumble | MBC5 rumble cartridges, with output to compatible SDL gamepads |
| PPU | 160 × 144 LCD, background/window/sprites, pixel FIFO, variable mode lengths, STAT/LY/LYC phases; CGB 15-bit RGB, 8 BG + 8 OBJ palettes, automatic boot-ROM compatibility colorization, tile attributes, priority, flips and VRAM banking |
| APU | Two pulse channels, wave and noise, frame sequencer, sweep, envelopes, wave RAM, stereo mixing and filtering; CGB PCM12/PCM34, speed-domain timing and revision-dependent channel behavior |
| Audio output | 48 kHz stereo output, adaptive pitch-preserving playback, crossfaded catch-up recovery and approximate HuC3 cartridge alarm/buzzer output, including supported programmable tone patterns |
| CPU | SM83 instruction set, interrupts, HALT and STOP, intra-cycle bus timing, CGB KEY1 speed switching and held CPU states |
| Memory/DMA | DMG memory map and OAM corruption; CGB 32 KiB banked WRAM, 16 KiB banked VRAM, HDMA/GDMA, bus arbitration with OAM DMA, no DMG OAM corruption on physical CGB |
| Timer | DIV/TIMA/TMA/TAC, divider edges, reload/interrupt timing; CGB speed-switch divider/reset phases and interrupt acknowledge behavior |
| Camera | Cartridge camera registers, 128 × 112 photos, test card, image file and optional connected camera input; game-controlled capture and album storage; read-only album viewer, native PNG and contact sheet export |
| Super Game Boy | SGB1/SGB2 palettes, screen attributes, downloaded 256 × 224 borders, screen masks, four local controllers, optional twelve-button mapping, save states and rewind |
| Cheats | Six-/nine-digit Game Genie, supported eight-digit GameShark RAM freezes, per-ROM lists and offline-only activation |
| Infrared | Native CGB RP register, LED, receiver envelope and self-reception; independent HuC1/HuC3 cartridge infrared; networked GoodBoy-to-GoodBoy optical communication |
| Host timing | Frame-target pacing, configurable maximum recovery speed, peer-aware recovery and bounded link synchronization |

### Scope and limitations

- CGB support is feature-complete for the implemented hardware scope and
  extensively regression-tested. This does not establish perfect emulation:
  revision-specific bus, LCD and APU behavior still needs physical
  hardware measurements, and palette power-up contents are unspecified.
  See [test results](#test-suite-results) and [TESTING.md](TESTING.md).
- CGB compatibility mode retains the monochrome mixer and hardware
  timing but displays the original firmware's automatic title/licensee
  selected RGB555 BG and OBJ palettes. GoodBoy skips the animated boot
  sequence, so boot-time button combinations for manual palette selection
  are not emulated. Physical DMG models retain the four-shade display.
- Early CGB PCM readout and envelope-write quirks differ by hardware
  revision. The generic SameSuite APU expected results are not universal
  silicon references; the remaining discrepancies require model-labelled
  measurements. The [cross-domain timing audit](TESTING.md#160-early-cgb-cross-domain-apu-timing-study)
  preserves the actual readback bytes, tests the shared CPU/divider/APU
  timeline and distinguishes hardware-oracle comparisons from regression
  fingerprints. The double-speed envelope PCM read-aperture candidate
  models the documented bit-level transients without changing the mixer,
  shared clock or state layout. Its precise aperture and CGB-0 variation
  are provisional pending physical validation.
- Infrared receiver timings are a deterministic nominal envelope, not a
  calibrated analog optical simulation. GoodBoy uses a nominal fixed virtual propagation delay for
  networked IR; BGB networking carries only the serial link.
- Specialty cartridge behavior is modeled within available hardware
  evidence: MBC7 sensor calibration and EEPROM programming time,
  Hudson optical behavior, HuC3 MCU service latency and buzzer output
  have not been comprehensively measured. HuC3 programmable tones support
  a bounded subset of the [GBKiss alarm pattern investigation](https://gbkiss.org/tech/alarm#pattern)
  (note lengths, pitches, rests, transposition and termination). The
  tempo and waveform are nominal approximations, not measured firmware
  behaviour. Unsupported or incomplete streams retain the generic buzzer;
  unknown extended calendar alarms remain deferred.
- Cartridge controllers beyond the supported list are not implemented. GBA hardware/timing is not a
  supported target. See [Super Game Boy](#super-game-boy) for SGB1/SGB2
  support and limitations.

For cartridge-specific behavior, validation and known limitations, see
[the integration tests](TESTING.md#integration-tests). The same
cartridge-loading interface is used for every supported mapper.

MMM01 multicarts (types `0x0B`–`0x0D`) start in their own game-selection
menu. Load the ROM normally; both physical-order dumps with the menu at the
end and older menu-first dumps are accepted. Use complete power-of-two ROM
images (32 KiB through 8 MiB); the tail header must identify MMM01 and have a
valid header checksum. The ROM file is never rewritten.
The mapper supports up to 8 MiB ROM and 128 KiB SRAM, including battery-backed
SRAM where indicated by the menu header. Reset returns to the menu;
save states and rewind retain the selected game and mapper registers.
Unusual mapper configurations still need verification on physical hardware.

**TPP1 1.0** homebrew cartridges (type `0xBC` with the extended TPP1
header) load through the normal ROM chooser. The
[published mapper specification](https://github.com/aaaaaa123456789/tpp1/blob/master/specification.md)
defines up to 1 GiB of ROM (65,536 banks), 2 MiB of SRAM (256 banks),
optional battery-backed SRAM, a week-based RTC and rumble. GoodBoy validates
the identification bytes, revision and declared ROM size before loading.
SRAM is stored in the normal `.sav` file only if the battery flag is set;
RTC-equipped cartridges use the existing 31-byte GBR v3
`<ROM filename>.rtc` record even without battery-backed SRAM. TPP1
registers are a view of the shared RTC's live and latched day count;
the original clock advancement and state paths are unchanged. Rumble uses the existing controller setting,
with three distinct guest speeds on cartridges declaring multiple speeds.
Reset/reopen restores the mapper's power-on mapping, while save states
and rewind retain its bank registers, SRAM, latch and motor state.
The existing RTC restore policy controls whether the live clock follows
a save/rewind or keeps elapsed time. The shared 128 MiB rewind budget
retains less history for large SRAM cartridges. Maximum-size ROMs
require sufficient contiguous host memory (especially on 32-bit Windows).
Physical debugger bank `FFFF` is reserved for mapped inspection; the CPU
and mapped debugger view can still access that ROM bank.
Only TPP1 revision 1.0 and ROM reads are supported, not writable flash
programming. Unspecified commands are ignored and unavailable windows
read as open bus. The RTC latch/set transfer completes immediately in
emulation; software must still respect the specification's access wait.
See [TPP1 validation](TESTING.md#160-tpp1-cartridge-controller-development).

MBC6 cartridges (type `0x20`) provide two independently banked 8 KiB
ROM/flash windows and two 4 KiB SRAM windows. Load the ROM normally.
The 32 KiB battery-backed SRAM is stored in the usual `.sav` file.
The separate 1 MiB flash array starts erased on a new cartridge;
its contents, 256-byte hidden area and persistent protection flag are
stored in `<ROM filename>.flash` (1,048,833 bytes). Back up both files
to keep the cartridge's persistent data. The original ROM is never
rewritten. Save states and rewind include the writable flash and any
in-progress flash command; the existing 128 MiB rewind limit means
MBC6 retains a shorter history than smaller cartridges.
The flash protocol and nominal operation timing are implemented from
published hardware documentation; physical-cartridge timing and the
commercial game have not yet been validated against physical hardware.
For mobile networking, see [Mobile Adapter GB](#mobile-adapter-gb).

Nintendo Power **GB Memory** cartridges use the G-MMC1 mapper and a
1 MiB writable flash chip. To load a complete cartridge dump, place the
128- or 256-byte hidden-sector mapping dump next to the ROM, with the
same stem and the extension `.map` (for example `collection.gb` and
`collection.map`). Open the ROM using the usual file chooser, drag-and-drop
or command line; a genuine map is always preferred. An unreadable or
wrong-sized map is an error, not a reason to synthesize a replacement.

If there is no map, GoodBoy can reconstruct one in memory:

- Standalone releases identified by `(NP)`, `(Nintendo Power)` or
  `(GB Memory)` in the filename (case-insensitive) use their cartridge
  header to infer the mapper and ROM/SRAM sizes. A complete smaller game
  image is padded to the physical 1 MiB flash capacity with erased bytes.
  Rename an otherwise unmarked standalone dump to, for example,
  `Super Mario Bros. Deluxe (Japan) (NP).gbc` to opt in.
- Full 1 MiB multicart dumps with a recognized official GB Memory menu
  header use its game table and the embedded cartridge headers to
  reconstruct each slot's ROM and SRAM allocation, even without an NP
  filename tag. Inconsistent, overlapping or unsupported allocations
  require the genuine map; no scan-and-guess fallback is used.

Ordinary unmarked ROMs retain their normal mapper. G-MMC1 cannot emulate
a cartridge's separate RTC, rumble motor or other special devices.
The inferred map contains only functional mapping entries, not the
original kiosk metadata, and is not written to a new `.map` file.
Entry zero is selected on power-up; use the cartridge's own game menu to
select other games. Both reset and non-reset mapping commands are supported.

The physical 128 KiB SRAM is saved in `collection.sav`; the main flash,
hidden map and protection flag are stored together in
`collection.gb.flash`, in the same format as MBC6. When the initial map
is inferred, the writable flash instead uses `collection.gb.flash.inferred`.
This keeps inferred flash changes separate: adding a genuine map later
uses the genuine seed and its own flash sidecar automatically. The SRAM
file is shared; back it up before switching to a map with different SRAM
offsets. The original ROM and map are never rewritten. To restore the
original flash and map, close the emulator and move the applicable flash
sidecar away (this discards flash changes when next opened, not SRAM).
Save states and rewind retain the selected game,
mapper latches, flash, SRAM and unfinished flash work. The rewind memory
cap limits history for these larger snapshots. The G-MMC1 MBC3 mapping
has no RTC and does not create an RTC file. The menu's reset-select
command reboots the guest using the selected game's boot header; an
active network link is disconnected for that explicit reset. Exact MMC
bus contention, reset pulse timing and commercial/physical cartridge
compatibility still need verification.

TAMA5 cartridges (type `0xFD`), used by *Game de Hakken!! Tamagotchi —
Osutchi to Mesutchi*, can be loaded normally. The 32-byte battery RAM
is saved in the usual `.sav` file and the TC8521 clock registers in the
52-byte GBR v3 `.rtc` sidecar. Back up both files. The initial calendar
is deterministic (00:00:00 on 1 January, year 00); set the desired time
in the game. The existing RTC pause, fast-forward, save-state, rewind
and offline catch-up policies apply without a separate host clock.
Calendar, hour mode, leap counter and alarm/auxiliary registers are
supported. Command completion and readiness are immediate approximations;
undocumented MCU commands, possible firmware caching and audible alarm
output are not fully modeled. Physical-cartridge validation is pending.

## Building from source

### Building with CMake

GoodBoy uses a single CMake build for Windows and Linux, also intended for
macOS. The hardware core is shared across platforms; SDL3 handles desktop
windows, native file selection, audio and gamepads. The repository contains
source code and documentation rather than prebuilt binaries, generated IDE
projects or a bundled SDL SDK. For prebuilt Windows x86/x64 packages,
Linux amd64 Debian packages and stable source code, see
[Releases](https://github.com/oppernerd/GoodBoy/releases).

Requirements:

- CMake 3.16 or later (3.21 or later for the Visual Studio 2022 generator).
- A C++20-capable toolchain (MSVC, GCC or Clang) and a C compiler for
  building SDL3 when necessary.
- The platform's usual development tools and libraries.
- Git and internet access for the first build to fetch Dear ImGui and, if necessary, SDL3.

**SDL3 is managed automatically.** CMake first looks for an installed SDL3
package compatible with version 3.2 or newer. If it cannot find one, it
downloads the official SDL3 3.4.0 release, verifies its pinned SHA-256
checksum, and builds SDL3 as part of the same project. Subsequent builds in
the same build directory reuse the downloaded source and build artifacts.
There is no need to download an SDK, copy headers or configure library
paths by hand.

**Dear ImGui is also managed automatically.** CMake fetches the pinned
Dear ImGui v1.92.5-docking commit and builds its SDL3 platform,
SDL_GPU and SDL_Renderer3 backends into GoodBoy. CMake caches the
checkout in the build directory. For an offline build using a previously
obtained copy of the exact docking release, use
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui-1.92.5-docking`.

SDL_GPU is the default renderer and uses a shared ImGui context for
floating diagnostic windows. Both backends are always built; there is no
compile-time renderer selection. If GPU or viewport initialization fails,
GoodBoy automatically starts with SDL_Renderer instead. Wayland also uses
the compatibility path because independent ImGui platform viewports are
not supported there by this frontend. The compatibility diagnostic
windows use the same compact ImGui layouts with native window title bars.
If GPU presentation fails after startup, restart with `--sdl-renderer`
to explicitly use the compatibility renderer. **Help → About GoodBoy...**
reports the active renderer and graphics driver.

#### Windows

Install Visual Studio 2022 (or its Build Tools) with the **Desktop
development with C++** workload, Windows SDK and CMake tools.

Generate a Visual Studio solution with CMake from PowerShell in the
repository root. Choose the architecture when configuring:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\GoodBoy.exe
```

For a 32-bit Windows executable, use `-A Win32` in a clean build directory
(or reconfigure after removing the previous architecture's CMake cache).
Open the generated solution in Visual Studio to develop and select Release
or Debug. Both x86 and x64 are supported.

The Windows executable includes application icon and version metadata.
The build packages `SDL3-LICENSE.txt` and `Dear-ImGui-LICENSE.txt` beside the
executable. Use **Settings → Preferences → File associations** to register
GoodBoy as a current-user handler for `.gb` and `.gbc`, then choose the default
application in Windows. Registration is optional and needs no administrator
privileges.

Visual Studio is a multi-configuration generator: choose Release at build
time using `--config Release`. Do not pass `-DCMAKE_BUILD_TYPE=Release`
when configuring Visual Studio (or Xcode or Ninja Multi-Config); CMake
will ignore it and may report that the variable was unused. Ordinary
Ninja and Unix Makefiles are single-configuration generators. GoodBoy
now defaults to Release when no build type is specified. To choose another
configuration explicitly, pass e.g. `-DCMAKE_BUILD_TYPE=Debug` at configure
time.

The last command opens the frontend; use **File → Open ROM** (Ctrl+O) to choose a cartridge. If you prefer the Visual Studio
IDE, open the CMake-generated solution in `build/`. GoodBoy is the default
startup project, with `Source Files` and `Header Files` filters; automatically
built SDL3 targets are grouped in an `SDL3` solution folder, and the ImGui target in a `Dear ImGui` folder. CMake's utility
projects handle build coordination and regeneration and can be left alone.

To build for 32-bit Windows,
use a separate build directory and replace `-A x64` with `-A Win32`.
CMake copies the linked SDL3 DLL beside GoodBoy when linking against
a shared SDL3 target; no separate runtime download is needed for this
build. It also copies `SDL3-LICENSE.txt` and `Dear-ImGui-LICENSE.txt`
into the same configuration's output directory, including static builds.
Keep these files with distributed binaries. For a nonstandard SDL3
installation whose license cannot be found, set
`-DGOODBOY_SDL3_LICENSE_FILE=/path/to/SDL3/LICENSE.txt` to the license
from that installation.

#### Linux

On a fresh Ubuntu or Debian installation, install the build tools first.
The commands below are suitable for Ubuntu 24.04 LTS and newer, including
Ubuntu running under WSL2. Adjust package names for other distributions.

```sh
sudo apt update
sudo apt install build-essential cmake git pkg-config ninja-build ca-certificates
```

**Option 1: Use the distribution's SDL3 packages (where available).**

Look for the SDL3 runtime (`libsdl3`, packaged as `libsdl3-0` on
Debian/Ubuntu) and development package (`libsdl3-dev`):

```sh
apt-cache policy libsdl3-0 libsdl3-dev
```

If compatible SDL3 3.2 or newer packages are available from your
distribution's repositories, install them with:

```sh
sudo apt install libsdl3-0 libsdl3-dev
```

The development package also pulls in its runtime dependency. CMake will
then use the installed SDL3 package rather than downloading a copy.
Package availability depends on the distribution and release; Ubuntu
24.04 LTS does not normally provide SDL3 in its standard repositories.
If the packages are unavailable or too old, use Option 2 below. Do not
substitute SDL2 packages.

**Option 2: Let CMake build SDL3 automatically.**

Install the system development libraries that enable SDL3's graphics,
audio, input and desktop integration. The following is a practical
dependency set for a fresh Ubuntu installation, covering both X11 and
Wayland as well as common audio backends:

```sh
sudo apt install \
    libasound2-dev libpulse-dev libpipewire-0.3-dev \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev \
    libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev \
    libwayland-dev wayland-protocols libdecor-0-dev \
    libgl-dev libegl-dev libgles-dev libdrm-dev libgbm-dev \
    libdbus-1-dev libudev-dev libibus-1.0-dev libusb-1.0-0-dev
```

CMake will download and build the pinned SDL3 release during the first
configuration and build. No separate SDL3 SDK installation is required.
The available backends are reported by SDL3's CMake configuration;
not every library above is required for every desktop configuration.
See [SDL3's Linux build documentation](https://wiki.libsdl.org/SDL3/README-linux)
for additional backend dependencies and other distributions.

For native file selection, either SDL3 route needs a working desktop
dialog backend. Installing Zenity provides a useful fallback, particularly
on minimal installations and WSL2 with WSLg:

```sh
sudo apt install zenity
```

CMake does not install system packages automatically. If you install
missing backend development packages after configuring SDL3, reconfigure
in a fresh build directory so SDL3 can detect them.

From the repository root:

```sh
cmake -S . -B build
cmake --build build --parallel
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

For the amd64 Debian package downloaded from Releases, run from its
download directory:

```sh
sudo apt install ./goodboy_1.5.0_amd64.deb
GoodBoy
```

The package includes the SDL3 runtime and dependency licenses. It
recommends `libvulkan1` (the Vulkan loader) along with the usual desktop
libraries. A working GPU driver is still needed for GPU rendering;
SDL_Renderer remains available when this is not possible.

For a source build, install GoodBoy to the default CMake prefix
(`/usr/local` by default on Linux):

```sh
sudo cmake --install build
GoodBoy
```

The executable is installed as `GoodBoy` (case-sensitive) in the prefix's
`bin` directory. Run it from any working directory where that directory is
on `PATH`. Launch `GoodBoy` without arguments to open the desktop frontend.
For installation without administrator privileges, use a per-user prefix:

```sh
cmake --install build --prefix "$HOME/.local"
"$HOME/.local/bin/GoodBoy"
```

If needed, add `$HOME/.local/bin` to your login session's `PATH` (you may
need to log out and back in so the desktop launcher sees it). You can also
set `-DCMAKE_INSTALL_PREFIX=...` when configuring CMake. For a
multi-configuration build, add `--config Release` to the install command.

The Linux install also adds **GoodBoy** to the desktop application menu,
with an application icon, distinct Game Boy and Game Boy Color file-type
icons in the standard hicolor theme, and a matching SDL application ID
(`io.github.oppernerd.goodboy`). An active icon theme can supply its own
ROM icons in preference to the installed fallback icons. The icon-only
MIME metadata also prevents a generic executable icon from masking the
ROM artwork. Open a ROM from the file manager via **Open With → GoodBoy**.
Installation uses the existing Game Boy ROM MIME types without changing
their recognition rules or choosing a default emulator on your behalf. If desired, choose GoodBoy as the default in
your desktop's file association settings. No additional launcher package
or administrator privileges are required for a user-local install.

Both the executable directory and the installation's data directory
must be discoverable by your desktop: standard `/usr`, `/usr/local` and
`$HOME/.local` prefixes are intended. For a custom prefix, make its bin
directory available on `PATH` and its data directory available in
`XDG_DATA_DIRS` (or install the desktop entry/icons under your configured
`XDG_DATA_HOME`). Direct installs refresh the desktop application, MIME and
icon caches when the respective update tools are available; staged packages
leave cache updates to their package manager. Window decorations, including title-bar icons and
non-resizable window behavior, are still subject to the compositor/window
manager.

When CMake built its own shared SDL3, installation includes the required
SDL3 runtime and license in the installation prefix. The SDL3 library lives in
GoodBoy's private library directory, with a relative runtime search path;
it does not replace a distribution's SDL3 package or require access to the
build directory. The Dear ImGui license is also installed. If CMake found an already-installed SDL3, GoodBoy continues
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

## Configuration

### Configuration file

GoodBoy uses one INI-style configuration for preferences, recent ROMs,
keyboard/gamepad bindings, emulator hotkeys, rumble, motion axes, saved
window positions and custom SDL gamepad mappings. Settings saved in the
GUI persist across launches; no separate `imgui.ini` is used.

Create the file in the following location:

| Platform | Configuration file |
| --- | --- |
| Windows | `goodboy.ini` beside the executable |
| Linux | `$XDG_CONFIG_HOME/goodboy/goodboy.conf`, or `~/.config/goodboy/goodboy.conf` if unset or empty |
| Other platforms | `goodboy.conf` beside the executable |

GoodBoy creates the Linux configuration directory automatically on startup.
An absolute `XDG_CONFIG_HOME` is respected; relative values are ignored.
The portable layout on other platforms is unchanged. Changes saved through
Preferences apply immediately where safe; restart after direct file edits.
Copy [goodboy.conf.example](goodboy.conf.example) to the appropriate
location and filename, or create the file yourself. If no configuration is
available, GoodBoy starts with its built-in defaults.

#### Format

Use the section names `[keyboard]`, `[joypad]`, `[gamecontrollerdb]`,
`[options]`, `[debug_windows]`, `[hotkeys.keyboard]` and
`[hotkeys.gamepad]`. Section and action names are case-insensitive.
Blank lines and full-line comments beginning with `#` or `;` are ignored.
Values are not stripped at an inline comment marker, so put comments on
their own lines. UTF-8 BOM, LF and CRLF files are supported.

For example:

```ini
[keyboard]
A = Z
B = X

[joypad]
A = east
B = south
Rumble = 30
MotionX = rightx
MotionY = righty

[gamecontrollerdb]
# Optional: load a full external SDL mapping database.
# File = gamecontrollerdb.txt
```

The supported action names are A, B, Start, Select, Up, Down, Left and
Right, plus optional SGBX, SGBY, SGBL and SGBR for
[extended SGB controls](#extended-sgb-controls). Set
`SGBExtendedControls = 1` in `[joypad]` to enable the extra input mapping;
the extra actions are unbound unless configured. Use SDL input names for
the corresponding keys and controller controls. Controller axes use a `+` or `-` suffix (for example, `leftx+`).
Repeat an action to assign multiple distinct physical controls to it.
Unspecified actions retain their defaults, while explicitly assigning
an action replaces that action's default bindings. Rumble strength is an
integer from 0 to 100 (default 50; 0 disables it). MBC7 stick axes can
also be selected with `MotionX` and `MotionY`; see
[motion controls](#mbc7-motion-controls).

Invalid or conflicting bindings fall back to defaults for their own
section; other valid sections are still usable. An invalid section header
or structurally invalid file is rejected. Missing sections use built-in
defaults. Unknown entries are preserved when Preferences writes the configuration.
See [goodboy.conf.example](goodboy.conf.example) for supported options and
hotkey syntax. Preferences writes display, audio, RTC and host timing
choices in `[options]`, and the two hotkey sections are independent from
`[keyboard]` and `[joypad]`. For emulator shortcuts, `None` disables an action,
and repeat entries add aliases (e.g. `Pause = F5` and `Pause = Ctrl+P`).
The GUI also maintains up to eight `RecentROM` paths. Prefer the
Preferences UI when changing options so they take effect without restarting.

#### Playback and window placement settings

The new rewind and window placement keys are optional; existing unified
configuration files remain compatible. The playback options are in
`[options]`:

| Key | Default | Meaning |
| --- | --- | --- |
| `FastForwardSpeed` | `2` | Shared fast-forward/rewind speed, 2–16× |
| `RewindSeconds` | `0` | In-memory history duration, 0–30 seconds (128 MiB cap; 0 disables) |
| `RTCStateRestore` | `0` | Restore the saved live RTC when loading or rewinding (`1`), or preserve the live RTC (`0`) |
| `RTCWhilePaused` | `0` | Offline-style RTC catch-up while idle-paused |
| `FastForwardRTC` | `1` | RTC follows fast-forward guest speed; `0` uses normal elapsed time |
| `WindowWidth`, `WindowHeight` | `WindowScale` preset if omitted | Last normal window dimensions |
| `WindowScale` | `6` | Last selected 2–6× window preset |
| `WindowX`, `WindowY` | Unset | Both coordinates of the last normal main-window position |
| `WindowMaximized` | `0` | Restore the main window maximized (`1`) |
| `Fullscreen` | `0` | Restore fullscreen independently of the saved normal placement |

Rewind has its own `Rewind` action in `[hotkeys.keyboard]` (default F7)
and `[hotkeys.gamepad]` (unbound by default).

GoodBoy maintains window positions on normal exit. For example:

```ini
[options]
WindowX = 100
WindowY = 100
WindowMaximized = 0
RewindSeconds = 10
FastForwardSpeed = 4

[debug_windows]
PPU = 100,100
APU = 160,160
CPU = 220,220
Memory = 280,280
```

The coordinates are desktop positions, not guest or LCD coordinates.
Negative values are valid for monitors left of or above the primary one.
Invalid or off-screen positions are ignored; on Wayland GoodBoy leaves
placement to the compositor. The four debugger positions are restored
only when the corresponding windows are opened. No preferences, About,
network or printer window position is saved. The existing file's input
bindings, mapping imports, other settings and unknown entries are retained.
See [goodboy.conf.example](goodboy.conf.example) for the complete template.

#### Migrating obsolete configuration files

The old standalone binding files are obsolete. The automatic loading of
a separate `gamecontrollerdb.txt` is also superseded by the unified
configuration. Migrate existing settings as follows:

| Obsolete standalone file | Replacement section |
| --- | --- |
| `goodboy.keys` | `[keyboard]` — copy the existing bindings. |
| `goodboy.pad` | `[joypad]` — copy bindings, rumble and motion settings. |
| `gamecontrollerdb.txt` | `[gamecontrollerdb]` — paste the SDL mapping records, or keep the database and reference it with `File = gamecontrollerdb.txt`. |

For backward compatibility, the old files are still read if the unified
configuration file does not exist. When Preferences first creates it,
existing bindings are migrated and an existing controller database is
referenced rather than discarded. Once `goodboy.ini` or `goodboy.conf`
exists, **only the unified configuration is used**, including when
individual sections are omitted or invalid. Omitted sections use built-in
defaults rather than inheriting settings from the obsolete files.

Old files are not changed or removed automatically. After migrating and
checking your bindings, you can delete the obsolete standalone binding
files. A separate SDL database may still be kept as an explicitly
imported resource; it is no longer a required companion configuration
file.

### SDL gamepad mapping database

For a joystick SDL does not recognize as a gamepad, put its raw SDL
mapping directly under `[gamecontrollerdb]`, one record per line.
These are SDL's standard controller database records:
`GUID,name,logical:raw,...,platform:Windows,` (or `platform:Linux,`).
Use the actual controller GUID and raw axis/button/hat indices reported
by SDL, and include the platform field and trailing comma. A record may
also be written as `Mapping = GUID,name,...,`.

Alternatively, use `File = gamecontrollerdb.txt` to read a complete
community database without pasting it into the configuration.
A relative path resolves against the configuration directory; absolute
paths are supported. Values containing spaces do not need quotes.
Multiple File entries are accepted; imported records are loaded first,
then inline mappings override them. Restart GoodBoy to apply changes.

SDL filters mappings by the current platform, and user entries can
supplement or override built-in mappings. Missing imported databases
and mapping-load failures are nonfatal. The log reports the number of
new mappings, not the number of updated mappings.

This section maps raw joystick controls to SDL's standard gamepad
controls. `[joypad]` maps those standard controls to the Game Boy;
it is not the place to put a raw SDL mapping. Motion, rumble, keyboard
bindings and existing gamepad hotplug behavior are unchanged.

See [SDL's gamepad mapping documentation](https://wiki.libsdl.org/SDL3/SDL_AddGamepadMapping)
for mapping syntax.

## Accuracy and testing

GoodBoy is developed and regression-tested against hardware-oriented test
ROMs and targeted diagnostic cases, including Blargg, Mooneye, GBMicrotest,
Mealybug, Gambatte's DMG and CGB tests, SameSuite, AGE and RTC3test. Hardware traces,
reference screenshots and DMG netlist investigations help distinguish
hardware behavior from assumptions made by a test or another emulator.

See [TESTING.md](TESTING.md) for suite sources, test procedures, expected
results and hardware-revision caveats. Obtain the test ROMs and their
references separately from the linked upstream projects. The production
source and binary packages do not bundle the ROMs or regression harnesses.
The separate [release-infrastructure branch](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure)
contains a licensed, pinned automated fixture subset and runner, used for
Windows x86/x64 and Linux amd64 release builds. The full local audit uses a
separate corpus and reference runner. In particular, rebuild GBMicrotest
from source: some of the distributed compiled ROMs are stale or defective.

### Test suite results

#### 1.5.0 release verification (31 December 2026)

The maintainer confirmed the full native Windows regression and local
audit passed at feature freeze, including the MGB, SGB1/SGB2 startup
timing, Camera album, debugger and Mobile Adapter improvements.
The local REON test using `localhost` successfully completed HTTP,
SMTP and POP3 sessions; the full metadata trace recorded no socket,
protocol or serial-console fallback errors. Independent Linux/GCC
headless checks of the accepted feature snapshot reported:

| Local check | Result |
| --- | ---: |
| Release-infrastructure fixtures | **1,988 passes, four known failures, zero unexpected and zero XPASS** (1,992 cases) |
| Pinned ROM/model endpoints | **28,009/28,009 exact** |
| Instrumented quiet paths | **30/30 exact** (guest state, scheduler/diagnostic counts, PCM and LCD; instruction trace off/on) |
| MGB / SGB1 / SGB2 hardware references | **66/66 each** |
| Mobile Adapter detached/attached RTC hardware-state comparisons | **3/3 exact pairs** (MBC3, HuC3 and TAMA5) |
| Mobile Adapter interoperability and hostname/IPv6 cable/IR probes | **9/9 groups passed** |
| Camera album export and debugger synthetic audits | **PASS** |

The local audit also covers the existing RTC, save-state, rewind,
cartridge persistence, printer, infrared, BGB, SGB controllers,
Mobile Adapter EEPROM and mail/packet diagnostics, and cheats.
See [TESTING.md](TESTING.md#current-release-test-matrix) for detailed scope,
including the historical SGB startup discrepancies corrected in this
release. These headless counts refer to the accepted feature snapshot; the
fresh version-bumped Linux headless fixture run again reproduced the
identical ordered 1,992-case result. The Windows result is
maintainer-reported; tagged package builds,
native packaged-desktop smoke tests and physical-hardware validation
remain distinct release checks.

#### 1.4.0 release verification (30 December 2026)

The maintainer reported the full Windows regression suite passed on the
final feature snapshot; both Game Genie and GameShark were exercised
interactively in Super Mario Land. The release
candidate was also checked in the Linux headless environment against the
previous feature snapshot, with cheats disabled for the compatibility corpus:

| Local check | Result |
| --- | ---: |
| Release-infrastructure fixtures | **1,988 passes, four known failures, zero unexpected results** (1,992 cases; identical ordered report) |
| Instrumented quiet paths | **18/18 exact** (counters, hardware state, PCM, LCD and diagnostics) |
| RTC hardware-state comparisons | **6/6 exact** (MBC3, HuC3 and TAMA5, Mobile Adapter detached/attached) |
| Game Genie / GameShark synthetic audit | **2/2 process runs** |
| BGB 1.4 local protocol peer | **PASS** |
| Mobile Adapter POP3/ACK/console diagnostic audit | **3/3 process runs** |

The separate camera, SGB2, extended controller, MMM01, MBC6, TAMA5,
GB Memory and Mobile Adapter development checks are described in
[TESTING.md](TESTING.md#current-release-test-matrix). The full Windows
audit result is maintainer-reported; its detailed endpoint/rescore files
were not independently inspected in this workspace. The 28,009-case
Linux reference replay below is historical (1.3.0), not a newly measured
1.4.0 result. The maintainer subsequently reported passing all three tagged 1.4.0
platform builds and regressions before publication; physical-hardware
validation remains a separate check.

#### 1.3.0 release regression (29 December 2026)

| Local audit comparison | Exact matches |
| --- | ---: |
| ROM/model endpoints (all ten DMG/CGB revisions) | **28,009/28,009** |
| Numeric reference scores | **19,789/19,789** |
| Audio/video reference scores | **2,305/2,305** |
| Register selection | **167/167** |
| AGE images | **24/24** |
| Quiet-path checks (1× and 16×, diagnostics opened/closed) | **176/176** |
| Game Boy Printer / network infrared | **8/8** groups each |
| Local BGB protocol peer, both pause directions and link-device exclusion | **PASS** |

The full local audit and rescoring, including printer and infrared, passed
on Linux (headless GCC) and native Windows (maintainer verified). The
endpoint replay uses 27,875 ROM/model configurations plus 134 extended-budget
repeats from the 1.1.0 audit. All independently re-scored reference rows
matched their pinned values, including the previously documented failures.
They are not additional unique ROM cases or an accuracy percentage.

The separate release-infrastructure fixture run on the 1.3.0 candidate
produced **1,988 passes, four known GBMicrotest failures and zero unexpected
results** out of 1,992 cases. No reference changes were needed. Native GUI,
physical hardware and final packaged-binary checks remain distinct from the
headless tests. See [TESTING.md](TESTING.md#current-release-test-matrix) for
per-model results and the exact scope.

#### Historical hardware-reference results (27 December 2026)

Raw nonmatching outcomes are retained, and alternative model selections
are reported separately. The following hardware-reference counts retain
their original denominators; the 1.3.0 audit reproduced the recorded
endpoint/reference selections.

| Supplied v7 selection | Matching / exercised | Notes |
| --- | ---: | --- |
| Mooneye standard | **891/891** | Extended register-test budget |
| Wilbertpol, original selection | 180/186 | Six shared CGB-C LY/LYC expectations |
| Wilbertpol, provisional D/E selection | **192/192** | Alternative selection; not additive |
| AGE registers / images | **95/95** / **24/24** | Eligible selections |
| Mealybug Tearoom | **71/71** | Model-labelled images |
| SameSuite, selected core | **115/115** | Overlaps expanded APU run |
| dmg-acid2 / cgb-acid2 | **10/10** / **6/6** | Exact images |
| cgb-acid-hell | 5/6 | Shared image; CGB-D differs by 176 pixels |
| **Core, original selection** | **1,397/1,404** | Six raw failures, one image difference, no timeouts |
| **Core, provisional D/E selection** | **1,409/1,410** | One image difference, no timeouts |
| Blargg | **79/80** | Standalone OAM timing defect covered by passing combined ROM |
| Gambatte numeric | **19,703/19,789** | 86 raw differences against shared references |
| Gambatte images | 1,253/1,321 | Exact image comparisons |
| Gambatte audio activity | 788/875 | Activity, not waveform equality |
| SameSuite APU (raw) | 314/420 | Includes other-revision suffixes |
| SameSuite APU (suffix-eligible) | **310/386** | Timing-compatible v7 / explicit-LDH build |
| Scribbltests | **50/50 scored** | 30 manual configurations unscored |
| Little Things GB / Turtle | **20/20** / **20/20** | Recorded selections |
| Strikethrough | **10/10** | Exact images |
| BullyGB | 5/6 | CGB-0 launch DIV expectation |

The earlier integrated RTC/mapper replay retained **27,383/27,383**
recorded endpoints across 3,675 physical DMG, 2,184 CGB compatibility
and 21,524 native CGB configurations. This was a separate stability
selection rather than a count of passing hardware oracles.
See [TESTING.md](TESTING.md#current-release-test-matrix) for the current
test matrix and [the historical integrated regression](TESTING.md#latest-integrated-regression)
for its detailed coverage.

#### 1.1.0 release regression (28 December 2026)

| Test scope | Matching / exercised |
| --- | ---: |
| Paired ROM/model configurations vs. 1.0.0 | **27,875/27,875** |
| Gambatte numeric / images / audio | **19,703/19,789** / **1,253/1,321** / **788/875** |
| SameSuite APU, v7 raw / suffix-eligible | **314/420** / **310/386** |
| AGE register / image references | **95/95** / **24/24** |
| Mealybug / DMG acid2 / CGB acid2 | **71/71** / **10/10** / **6/6** |
| GBMicrotest, scored DMG-B and DMG-C | **481/483** each |
| Save-state replay / fast-forward / quiet-path regressions | **132/132** / **176/176** / **176/176** |
| BGB-compatible protocol and live Windows BGB interoperability | **PASS** |

No new discrepancies were observed in the paired endpoints or re-scored
hardware-reference selections. Known mismatches remain recorded rather
than converted to passes. Some historical reference scores were checked
for endpoint stability rather than newly scored to completion. The
headless run used SDL3/ImGui stubs; the maintainer verified GoodBoy with
BGB on Windows. The detailed coverage and limitations are in
[TESTING.md](TESTING.md#current-release-test-matrix).

#### Cartridge and controller validation

| Test | Result |
| --- | --- |
| MBC3/MBC30 banking | **80/80** guest configurations; **342,734** direct assertions |
| MBC3 Tester (MBC30) | **255/255** nonzero bank choices; exact DMG-B reference image |
| MBC7 device implementation | **22/22** guest configurations; **55,942** direct assertions |
| MBC7 EEPROM recheck after warning cleanup | **28,534/28,534** assertions across 22 model/mode configurations; 20/20 separate guest latch checks unchanged |
| SDL3 controller database | **79/79** focused assertions |
| Configurable motion axes | **125/125** focused assertions |
| Motion input to actual MBC7 registers | **178/178** focused assertions |
| Virtual-controller stress | **40,000** frames; **136,234** assertions, motion on/off |
| CPU/APU boolean flag packing | **4,096/4,096** exhaustive cases |
| HuC1 banking, SRAM and cartridge IR (initial integration) | **450,851** direct assertions; **20/20** guest configurations |
| HuC3 banking, MCU, RTC and persistence (latest revision) | **450,453** direct assertions; **20/20** guest configurations |
| HuC3 alarms, repeat periods, deferred commands and host PCM overlay | **88,667** direct assertions; **20/20** alarm guest configurations |
| Shared RTC dispatch, legacy saves and clock ownership | **347** direct assertions |
| Original versus extended MBC3 RTC | **20,000** mixed operations; identical result digest |

The original mapper tests cover ROM and SRAM banking, RTC selection and
persistence, EEPROM commands and busy timing, sensor latching and mapper
gating. The newer SDL tests cover mapping overrides, hotplug,
configurable axes and polarity, fallback behavior and the motion-to-guest
register bridge. All three focused SDL harnesses also passed with
AddressSanitizer and UndefinedBehaviorSanitizer enabled.
Kirby Tilt 'n' Tumble was previously exercised in native CGB double
speed with equivalent sensor and stick input producing identical
sampled game state and rendered frames.

The HuC1/HuC3 direct diagnostics cover 22 model/mode configurations
and supplementary persistence/mirroring cases. Earlier scripted smoke
tests of Pocket Bomber Man (HuC1) and Robopon Star (HuC3) matched
their preceding implementation at captured frame and state checkpoints.
The final RTC regression also included targeted tests that prove MCU
master timestamps and host pacing anchors cannot advance calendar
time on their own. These are separate checks, not additive hardware-oracle
scores. Physical Hudson cartridge behavior, custom alarm audio and
physical controller calibration remain verification opportunities.

#### DMG-CPU B (historical source-pinned selection)

| Test suite | Result | Coverage and notes |
| --- | ---: | --- |
| Blargg | **43/44** | One incomplete standalone OAM test; passing combined OAM ROM. |
| Mooneye | **94/94** | Selected acceptance and cartridge tests. |
| Mooneye (wilbertpol) | **95/95** | Selected DMG cases; re-executed with the suite's terminal marker. |
| GBMicrotest (rebuilt) | **481/483** | Two original oracle mismatches, independently confirmed against dmg-sim; 30 manual cases not scored. |
| Gambatte DMG hardware tests | **1,873/1,873** | 1,651 numeric, 133 image, 89 audio. |
| Mealybug Tearoom | **24/24** | Exact shade matches against two DMG-B and 22 DMG-blob references. |
| SameSuite | **5/5** | Selected DMG-compatible cases. |
| AGE register tests | **10/11** | Remaining mismatch against a DMG-C OAM reference. |
| AGE visual tests | **2/3** | Remaining difference against a DMG-C palette-write image. |
| dmg-acid2 | **Pass** | All 23,040 pixels match. |
| RTC3test | **3/3 pages matched** | Earlier OAM DMA revision: basic, range and sub-second-write pages matched the prior baseline; differential result, not a new hardware-oracle score. |
| MBC3 Tester (MBC30) | **255/255 bank choices** | DMG-B success reference matches all 23,040 pixels; CGB compatibility matches after normalizing the reference palette. |

The selected 2,567-case DMG-B regression retains the previously
recorded verdicts, shade-framebuffer and state/PCM comparison results.
The combined experimental APU correction was also checked directly
against the preceding accepted core: all 2,567 state/PCM and framebuffer
comparisons were exact. The two GBMicrotest oracle discrepancies remain
`halt_op_dupe_delay` and `stat_write_glitch_l154_d`; corrected-expectation
diagnostics pass 483/483, but the original result remains 481/483.

#### DMG revision-specific checks

| Model | Test selection | Result |
| --- | --- | ---: |
| DMG-0 | Selected Mooneye (including 3 launch-model boot cases) | **93/93** |
| DMG-A/B/C | Shared boot DIV, HWIO, registers and serial startup alignment | **4/4 per model** |
| DMG-C | AGE register tests | **11/11** |
| DMG-C | AGE visual tests | **3/3** |
| DMG-C | Combined matching AGE and shared boot references | **18/18** |
| DMG-C | Additional shared-path comparisons against the preceding revision | **760/760 retained** |

All available model-labelled DMG-C AGE tests pass; the two AGE
differences in the DMG-B table are comparisons against DMG-C references,
not known DMG-C failures. DMG-C also retains the shared GBMicrotest
oracle disagreements and the incomplete standalone Blargg OAM case
(727 passes, 30 manual, 2 oracle disagreements and 1 incomplete in
the 760 shared-path executions). The shared boot tests on A/B were
verified previously; the C results and DMG-0 selection were rerun here.

#### Game Boy Color and Gambatte DMG-B

| Model | Gambatte numeric | Gambatte images | Gambatte audio | SameSuite APU, raw | SameSuite APU, eligible |
| --- | ---: | ---: | ---: | ---: | ---: |
| DMG-B | **1,651/1,651** | **133/133** | **89/89** | — | — |
| CGB-0 | 3,006/3,023 | 195/198 | 122/131 | 43/70 | 43/67 |
| CGB-A | 3,013/3,023 | 195/198 | **131/131** | 63/70 | 59/63 |
| CGB-B | 3,013/3,023 | 195/198 | **131/131** | 43/70 | 43/67 |
| CGB-C | **3,023/3,023** | 195/198 | **131/131** | 39/70 | 39/63 |
| CGB-D | 3,016/3,023 | 170/198 | 92/131 | 63/70 | **63/63** |
| CGB-E | 2,981/3,023 | 170/198 | 92/131 | 63/70 | **63/63** |
| **Total** | **19,703/19,789** | **1,253/1,321** | **788/875** | **314/420** | **310/386** |

The full v7 numeric selection retained all previous oracle values and
verdicts. The default CGB-C matches all 3,023 numeric and 131 audio
activity expectations. CGB-D/E each pass all 63 applicable SameSuite APU
tests; SameBoy also reproduces the 76 remaining eligible early-CGB
failures. The unmodified RGBDS 1.0.4 source rebuild separately scores
287/420 raw and 286/386 eligible; the timing-compatible explicit-LDH
rebuild matches v7.

Raw comparisons against common CGB-C references are not necessarily
defects on other revisions. The remaining discrepancies require
revision-specific hardware verification. See
[TESTING.md](TESTING.md#current-release-test-matrix) for the test matrix
and the recorded limitations.

#### Earlier CGB timing-correction regression (26 December 2026)

The following historical comparison is retained because it documents
the intended APU changes relative to the preceding implementation.

| Regression selection | Configurations | Unchanged comparisons | Accounted-for APU changes |
| --- | ---: | ---: | ---: |
| Established 28-table regression (includes 15,330 CGB numeric and 2,567 DMG executions) | 31,300 | 31,270 | 30 |
| Supplemental numeric, Mooneye, AGE and acid-image configurations | 3,430 | 3,430 | 0 |
| Wilbertpol DMG tests | 95 | 95 | 0 |
| Separate paired PCM/state comparisons | 786 | 786 | 0 |
| Paired clock-domain/frame comparisons | 309 | 309 | 0 |
| Long-running CGB stress comparisons | 54 | 54 | 0 |
| **Established regression subtotal** | **35,974** | **35,944** | **30** |
| Additional DMG-0 Mooneye comparisons | 93 | 93 | 0 |
| Additional DMG-C shared-path comparisons | 760 | 760 | 0 |
| DMG-C shared boot and AGE comparisons | 18 | 18 | 0 |
| **Total (including overlapping selections)** | **36,845** | **36,815** | **30** |

All 36 tables completed without an unexpected regression. Relative
to the previous fully recorded compatibility-colorization matrix,
36,815 comparisons retain their results and 30 SameSuite rows have
accounted-for changes: 27 fail-to-pass transitions and three
still-failing sweep-restart cases with changed timing/readback.
That 420-case paired SameSuite run independently verifies the
15 newly passing cases and 274 additional matching readback bytes
against the immediate pre-correction build. All 786 paired PCM/state,
309 clock-domain/frame and 54 stress comparisons are unchanged
against that accepted build. The aggregate includes overlapping
selections and known mismatches; it is not a count of unique passing
ROMs or proof of perfect hardware emulation.

Additional post-boot validation (separate from the 36,845 regression
comparisons):

| Diagnostic | Result |
| --- | ---: |
| Initial cartridge I/O reads agreed upon by Gambatte and SameBoy | **16,971/16,971** |
| CGB-0 initial APU LCD-numeric cases, original-firmware replay | **4/4** |
| CGB-0 initial APU audio-activity cases, original-firmware replay | **9/9** |

The initial-I/O audit included 17,934 guest-visible reads across 14
model/mode configurations. Of the 963 reads where the reference cores
differed, GoodBoy matched at least one in 931; the other 32 are DMG
wave RAM reads of untouched power-up contents. DMG-A and DMG-C also
matched the DMG-B startup probes (10/10 each). These are independent
emulator comparisons, not new physical hardware captures.

Additional revision-specific DMA validation (separate from the 36,845
regression comparisons):

| Diagnostic | Result |
| --- | ---: |
| Early-CGB WRAM DMA cases against matching SameBoy models | **30/30** |
| CGB-C control cases against SameBoy and Gambatte | **10/10** |
| Paired DMA phase/WRAM address and speed probes | **360/360** |
| Exhaustive CPU/DMA byte-pair diagnostic signatures | **16/16** |

The exhaustive audit uses four source/speed configurations on each
of CGB-0/A/B/C, in both emulators, testing all 65,536 ordered byte
pairs per configuration. These are corroborating emulator results,
not new physical measurements, and are not added to the raw suite
denominators.

Additional colorization-specific validation:

| Selection | Exact matches |
| --- | ---: |
| CGB compatibility hardware RGB references (Mealybug, AGE, dmg-acid2) | **62/62** |
| SameBoy with original CGB firmware (35 headers × 3 scenes × 6 models) | **630/630** |
| Physical DMG fused vs. scalar drawing (4 models × 9 probes) | **36/36** |

The fused DMG path remains enabled and verified, with over 4.8 million
fused drawing calls in the historical selection. The official extended
CGB compatibility fused path retains the physical CGB master-coordinate
fetch apertures, scan/blanking quiet intervals and original transient
palette behavior. All **25,148/25,148** regression comparisons against
the immediately preceding compatibility-scheduler revision matched
exactly. These are parity results, not a change to the hardware-oracle
pass counts. The Linux Release build with SDL3 3.4.0 compiled and ran
DMG, CGB compatibility and native CGB diagnostic ROMs using SDL dummy
video/audio backends. This does not constitute a real audio-device or
display test.

#### Link and infrared verification

Previously recorded integration results (before the final CGB timing
corrections; not rerun as part of the final headless regression):

- GoodBoy-to-GoodBoy: five localhost serial sessions covering mixed
  speeds, artificial stalls, offset/rollover and DMG-to-DMG
  communication, with 600/600 verified byte exchanges; another six
  spacing-probe sessions verified 720/720 bytes.
- Live BGB serial: BGB as master successfully completed the 120-byte
  speed sweep. In the reverse direction, all six spaced tests passed
  720/720, including normal/fast serial and mixed/double CPU speeds.
  A previous unspaced sweep received an explicit inactive reply at its
  third fast byte. This is a remaining interoperability limitation,
  not a reason to alter the emulated serial clock.
- Original infrared receiver (before the 1.6.0 short-pulse refinement):
  3,396/3,420 observations agree with SameBoy 1.0.2, including
  all 3,072 RP register-mask samples. The 24 intentional differences
  arise from GoodBoy allowing the receiver to fade under prolonged
  illumination. 60,000 randomized lazy/scalar comparisons and eight
  edge/long-gap checks passed. These are deterministic model checks,
  not optical measurements on each physical CGB revision. The later
  [1.6.0 short-pulse refinement](TESTING.md#160-infrared-receiver-refinement-development)
  intentionally reduces the warmed threshold while preserving cold rise,
  sustained-light fade, RP masks and the existing archive layout.

The 1.3.0 audit additionally passed the local BGB protocol handshake/pause
checks and the eight network infrared groups, including DMG/CGB mixed
endpoints and RTC preservation. The maintainer verified game infrared
communication and printer output on Windows. The local protocol peer is
not a fresh live BGB application or physical optical test.

See [TESTING.md](TESTING.md) for pinned inputs, completion conditions,
known discrepancies, integration checks and the distinction between
oracle scoring and differential regression. No suites are bundled with
the emulator, and different suites must not be added into one overall
accuracy percentage.

## Architecture

GoodBoy targets the original monochrome Game Boy, Game Boy Pocket (MGB) and all six CPU-CGB
revisions (0, A, B, C, D and E). DMG-CPU B is the default monochrome
model and CGB-C is the default Color model. DMG-0/A/B/C are selectable
physical revisions. DMG-0 has a distinct launch-firmware post-boot
state; DMG-A/B/C share the established DMG initialization, including
header-checksum-dependent AF flags. MGB shares that initialization
with `A=0xFF` and the ordinary DMG timing path. DMG-C also
has revision-selected OAM overlap and first-pixel palette behavior. Support
includes native Color mode and the CGB's monochrome compatibility mode. The physical hardware revision and the cartridge's
operating mode are separate choices. CGB-0 uses a deterministic zero-filled
wave RAM power-up seed (its original firmware leaves wave RAM untouched);
CGB-A through E retain the firmware's alternating `00 FF` pattern. All
models initialize the analog APU at the settled boot-chime DC level,
so skipping the boot animation does not introduce a spurious startup click. The skip-boot RAM projection also
restores the firmware-written HRAM stack residue and CGB WRAM bank 2
palette workspace, including title-dependent data and the CGB-0
staging bytes. Untouched SRAM keeps the deterministic cold-power policy.
GoodBoy reconstructs the original firmware handoff rather than replacing
it with a common test-oriented startup state. In particular, the
CGB-0 boot path advances the divider and APU sequencer differently from
later CGB firmware; tests that assume the CGB-C handoff can legitimately
produce different results on CGB-0.


See **[ARCHITECTURE.md](ARCHITECTURE.md)** for an implementation-oriented
guide to clock positions, physical domains, quiet-window admission,
fused drawing, memory arbitration, cartridge peripherals and the
guest/host split. The following is an overview.

### Explicit clock phases and hardware clock domains

The DMG runs at 4,194,304 T-clocks per second. A complete LCD frame spans
70,224 T-clocks, giving a nominal refresh rate of approximately 59.73 Hz.

In the DMG scheduler, the T-clock is the fundamental guest time unit,
but a T-clock does not have to be an indivisible operation. The shared clock model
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

### CGB clock domains

CGB hardware adds a separate 8,388,608 Hz master oscillator coordinate.
The CPU runs at 4,194,304 Hz in normal speed and 8,388,608 Hz in double
speed. The LCD continues at 4,194,304 dots per second, independently of
CPU speed; a normal frame is still 70,224 dots (140,448 master periods).

| Domain | Normal speed | Double speed |
| --- | ---: | ---: |
| Master oscillator | 8,388,608 Hz | 8,388,608 Hz |
| CPU/TIMA divider and internal serial clock source | 4,194,304 Hz | 8,388,608 Hz |
| PPU dot clock | 4,194,304 Hz | 4,194,304 Hz |
| APU base timing | 4,194,304 Hz | 4,194,304 Hz |

The CGB scheduler ([src/cgb_peripheral_clock.h](src/cgb_peripheral_clock.h))
uses distinct CPU and dot edges while preserving phase-specific
observations. KEY1/STOP changes the CPU clock domain, with a settling
aperture, divider reset and CPU hold; it does not double the display or
audio rate. CGB-specific bus arbitration handles the interaction of
VRAM DMA, OAM DMA and CPU access. CGB register latches, timing and APU
revision branches are separate where the hardware differs.

The mature DMG quiet-window scheduler remains the physical DMG execution
path. Model selection occurs at existing CPU windows/observations;
DMG does not enter a CGB master-oscillator loop. CGB now has its own
cross-domain quiet-window scheduler. It combines CPU-domain admission
checks, specializes aligned normal-speed and double-speed windows,
and retains a general unaligned path. Eligible PPU spans and APU quiet
prefixes can be advanced together; outstanding live events retain their
original clock coordinates. CPU HALT quiet windows also work on DMG
and CGB.

CGB compatibility mode has a separately specialized scheduler and
renderer. Native-only features such as double speed, VRAM DMA and
fast serial selection are excluded from its execution path, while
CGB timer, interrupt, OAM DMA, LCD and APU behavior remains physical
CGB behavior. Both native and compatibility renderers have their own
refill-aware fused drawing paths. Scalar phase-specific execution
remains the fallback for observations and unsafe windows.

The infrared receiver illustrates the same approach: it has no
autonomous interrupt or DMA output, so its envelope is settled lazily
on RP access or light changes using elapsed master periods. It need not
be polled on every CPU clock, and double speed does not alter its timing.

### Cartridge peripherals and shared RTC

All cartridge controllers feed the same cached memory-bus mapping.
Peripheral registers, including the RTC, EEPROM, tilt sensor and
cartridge infrared, are accessed through the decoded cartridge
window. MBC3/MBC30, HuC3 and TAMA5 reuse the original emulated-time RTC
divider and explicit emulated-clock advancement; only `rtc.cpp` owns the calendar,
offline progression, wall timestamps and RTC file serialization.
HuC3 consumes calendar outputs and submits timestamp writes; TAMA5
translates its MCU mailbox commands to RTC register operations. Neither
maintains its own clock. See [ARCHITECTURE.md](ARCHITECTURE.md) and
[RTC validation](TESTING.md#shared-rtc-implementation-and-persistence).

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
advance guest CPU, PPU or APU clocks on their own. Frame advance and
fast-forward use the normal scheduler; their audio and pacing policies
are separate from guest hardware. The RTC has explicit elapsed-time
options rather than a separate calendar. See [ARCHITECTURE.md](ARCHITECTURE.md)
for those policies and the save-state restore and diagnostic boundaries.

### Serial links

GoodBoy implements the Game Boy serial hardware and a TCP transport
compatible with the BGB link protocol. Two GoodBoy instances can communicate
directly, or a GoodBoy instance can connect to BGB.

CGB-native transfers support both normal and fast serial rates at
either CPU speed. The network control field carries fast-clock and
double-speed flags; the passive receiver uses the master's bit period,
not its own CPU speed. The BGB wire timestamp remains based on LCD-dot
time divided by two (2,097,152 ticks per second), not the raw
double-speed CPU counter. The wire clock rate therefore stays the same
when KEY1 changes.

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

See the companion [BGB-protocol.md](BGB-protocol.md) for the detailed
protocol investigation, rollover behavior, synchronization policy and
network tests. The CGB serial tests include live BGB interoperability:
the six spaced master-to-BGB-slave diagnostics passed 720/720 bytes.
Very tightly spaced transfers can still be rejected by BGB when it is
the external-clock peer; GoodBoy does not slow down the guest serial
hardware to mask this limitation. See [TESTING.md](TESTING.md) for details.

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
| CPU and scheduler | Advance ordinary clock windows in bulk; batch certified HALT M-cycles; use aligned CGB quiet windows and separate live tails. | Bus accesses, interrupt sampling, host/input boundaries and the order of peripheral events. |
| Timer | Advance the divider across a certified quiet interval. | Divider edges, TIMA changes, reloads and interrupt requests. |
| PPU | Retain settled LCD control state, coalesce eligible non-drawing intervals, and fuse certified BG drawing spans on DMG, CGB compatibility and native CGB hardware. | OAM entry sampling, live pixel generation, palette sampling and LCD mode transitions. |
| APU | Retain stable control state and coalesce short spans between relevant local events. | Wave and noise transitions, divider-driven events and every raw audio sample boundary. |
| Memory bus | Reuse derived ROM and external RAM mappings. | Bank changes, RAM enables, RTC selection and hardware access restrictions. |
| DMA and serial | Avoid unnecessary per-clock dispatch when the respective paths are inactive or quiet. | DMA ownership and transfers, serial clock edges, and scheduled link events. |

The DMG peripheral scheduler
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
ordinary games. The 48 kHz APU output includes the analytical
high-pass stage and quiet control spans; the PPU also uses a
refill-aware fused drawing path and cached palette/priority state.
CGB compatibility mode has its own extended, refill-aware fused
drawing path. It operates on aligned, certified CPU/PPU quiet windows,
preserving CGB master-clock map and bitplane fetch apertures, rather
than borrowing the DMG timing shortcut. The compatibility palette
resolver is specialized at the scheduler dispatch and uses a combined
shade/RGB555 cache for settled palette inputs. Transient palette writes
retain their original timing. Native CGB has a separate fused
implementation using the actual tile attributes and RGB555 palettes,
with fixed-size common chunks and retained pixel-output latches;
it does not substitute the compatibility mixer. The scheduler can
retire the already completed PPU span and handle just the live APU
tail when admission permits. The physical DMG renderer retains its
own timing. All three are timing-preserving optimized paths, not
user-selectable accuracy reductions.

### Measured performance

A headless benchmark of seven commercial DMG games on 24 December 2026
measured the earlier official refill-aware PPU revision, including the
analytical APU high-pass and quiet-interval work. It ran on one pinned
AMD EPYC 9V74 CPU, GCC 14.2 Release, with the production guest scheduler,
PPU and APU active, but without native presentation or audio-device
overhead.

| Audio delivery rate | GoodBoy vs. SameBoy 1.0.2 | GoodBoy vs. Gambatte (libretro) |
| --- | ---: | ---: |
| 48,000 Hz | 122.9% | 84.4% |
| 32,768 Hz | 124.5% | 89.9% |

The ratios are geometric means across seven games of median paired
throughputs (five randomized rounds per game). At 48 kHz, Gambatte's
native 32,768 Hz output was converted to 48 kHz using SDL3; SameBoy and
GoodBoy synthesized at the requested rate. At 32,768 Hz all three used
that rate directly. The rate-matched GoodBoy build changed only the
compile-time output-rate constant; the shipped build remains 48 kHz.
A focused confirmation run at 32,768 Hz gave 85.1% of Gambatte;
pooling both runs yielded 89.2%, illustrating the variability of the
shared test host. The benchmark is not evidence that reducing GoodBoy's
sample rate reliably improves throughput.

These are historical DMG measurements, not a fresh benchmark of the
current desktop executable or the subsequently optimized CGB scheduler.
The clock-domain foundation preserves the DMG scheduler, but native
CGB adds workload. Hardware and audio models
differ between emulators; the ratios do not isolate the cost of the
phase architecture alone.

A 26 December 2026 self-comparison of seven commercial DMG games
measured the official extended CGB compatibility renderer at 48 kHz,
using the shared CGB-C/DMG-B hardware-core Release build. In a paired
four-way comparison against the preceding compatibility scheduler,
compatibility throughput relative to physical DMG was 84.1%
before and 86.9% after the change. A separate, longer direct
comparison measured 87.8% of DMG throughput (six 1,200-frame
samples per game; geometric mean of per-game median paired ratios).
All gameplay endpoint comparisons matched within each hardware model.
These headless results exclude presentation/audio-device overhead and
are subject to host timing variance.

For performance testing, use Release builds, disable debug rendering
and tracing, and measure representative gameplay rather than relying
only on synthetic test ROMs or narrowly chosen worst-case workloads.
Compare guest state and output as well as throughput when changing
optimization paths.

## Command-line options

The graphical interface is the default way to open games, select models
and manage links. The switches below are optional startup overrides for
scripts, diagnostics and reproducible launches; they apply only to the
current process. The
command line is parsed once into a central configuration map before SDL
initialization and before the emulation worker starts.

- Both single and double hyphens are accepted (e.g. `-rom` and `--rom`).
- Supply values as separate arguments: `-rom "My games/game.gb"`, not
  `--rom=game.gb`. A single positional ROM path is also accepted, e.g.
  `GoodBoy.exe "My games/game.gb"`; do not combine it with `-rom`.
- Options may appear in any order. Unknown, duplicate, missing or invalid
  options are reported at startup and cause the program to exit.
- Omitting an option selects its default; no settings need to be cleared
  between launches. The old `GOODBOY_*` environment variables are no
  longer used for application options.

Windows Release builds launch without creating a console. They reuse a
terminal or redirected output when started from one. Without a terminal,
console-bound errors appear in a native Windows error dialog instead.
Only explicitly requested help or tracing opens a console on demand.
Debug builds retain the usual development console. Because Windows treats
Release as a graphical application, interactive shells may return before
it exits. To wait for a command-line run in Command Prompt, use
`start "" /b /wait GoodBoy.exe -help`. In PowerShell, use
`Start-Process .\GoodBoy.exe -ArgumentList "-help" -NoNewWindow -Wait`.

Use `./GoodBoy -help` or `.\GoodBoy.exe -help` to print the built-in
option list without opening the emulator window. For example, replace the old
`GOODBOY_MAX_RECOVERY_OVERSPEED=25` setting with the option
`-max-recovery-overspeed 25`. Likewise, replace the old link environment
settings with `-bgb-listen` or `-bgb-connect` followed by the endpoint.
No environment configuration is needed for normal use.

| Switch | Default | Description |
| --- | --- | --- |
| `-rom PATH` or positional `PATH` | Desktop frontend | Open one ROM directly, quoting paths with spaces. |
| `-allow-invalid-header` | Diagnostic | Permit intentionally malformed cartridge headers (not save files). |
| `-model MODEL` | `auto` | Physical hardware: `auto`, `dmg` (alias of `dmg-b`), `dmg-0`, `dmg-a`, `dmg-b`, `dmg-c`, `cgb` (alias of `cgb-c`), `cgb-0`, `cgb-a`, `cgb-b`, `cgb-c`, `cgb-d`, `cgb-e`, `sgb1` (original NTSC Super Game Boy), `sgb2` (alias `sgb`), `mgb` (Game Boy Pocket). |
| `-compat MODE` | `auto` | CGB mode selection: `auto`, `force` (A=11h), `dmg` (A=01h). |
| `-motion MODE` | `auto` | MBC7 input: `auto`, `sensor`, `stick`, `off`. See [motion controls](#mbc7-motion-controls). |
| `-sdl-renderer` | Off | Force the SDL_Renderer compatibility backend for this launch. |
| `-help` | Off | Print the list of switches and exit. |

### MBC7 motion controls

For cartridges such as Kirby Tilt 'n' Tumble, the default `-motion auto`
prefers an accelerometer on a connected SDL gamepad. Hold the controller
roughly level and tilt it in the desired direction. The standard SDL
accelerometer, or a right/left split-controller accelerometer, is used;
its two in-plane axes are converted from m/s² to units of g.

Without an available accelerometer, the right stick controls tilt
(the left stick is used for controllers with no right stick). The radial
12% dead zone produces neutral acceleration near the center, with a
continuous response up to one g; releasing the stick returns to neutral.
Existing digital bindings are unchanged. The right stick is not mapped
to the Game Boy D-pad by default.

To use the left stick for tilt instead (for example with a virtual
controller such as V-Pad), add both settings to the `[joypad]` section:

```ini
[joypad]
MotionX = leftx
MotionY = lefty
```

Select any two distinct full bipolar SDL stick axes: `leftx`, `lefty`,
`rightx` or `righty`. A trailing minus reverses an axis (e.g.
`MotionY = lefty-`); no suffix or a trailing plus preserves its normal
direction. Unlike ordinary button bindings, these are full analog axes,
not digital half-axis selections. Both properties must be supplied
together. Omit both to retain automatic right-stick/left-stick selection.
An explicitly selected axis that a controller lacks is not silently
replaced with another axis: that controller cannot supply stick motion,
but a different connected controller or an enabled physical sensor can.

Motion settings do not implicitly consume or reassign ordinary buttons
and directions. The left stick also drives the Game Boy D-pad by default.
If you want it to control **only** tilt, explicitly bind the four Game Boy
directions to the physical D-pad:

```ini
[joypad]
MotionX = leftx
MotionY = lefty
Up = dpup
Down = dpdown
Left = dpleft
Right = dpright
```

The settings are read once at startup and apply only to MBC7 stick input.
Physical accelerometer orientation, mode selection, and other cartridge
input are unchanged. Use `-motion stick` to force the selected axes even
if the controller also exposes a physical accelerometer.

| Mode | Behavior |
| --- | --- |
| `-motion auto` | Use a working accelerometer if present, otherwise a stick (default). |
| `-motion sensor` | Accelerometer only; neutral without a usable sensor. |
| `-motion stick` | Analog stick only, even when a sensor is present. |
| `-motion off` | Neutral; disables cartridge motion input. |

For example:

```sh
./GoodBoy -rom "Kirby - Tilt 'n' Tumble (USA).gbc" -motion stick
```

With multiple pads, the first usable sensor takes priority over sticks
in attachment order. Disconnecting the active controller selects another
available source or returns to neutral. Only MBC7 cartridges enable this
input. The frontend publishes a coherent two-axis sample at the existing
guest-frame input boundary; the guest still decides when to latch the
sensor registers. The stick models tilt rather than a full physical
shake/jerk or a third acceleration axis. In Kirby Tilt 'n' Tumble, a
quick forward/back reversal of the stick can trigger the jump gesture;
this was verified with scripted stick input during Level 1-1.

### Model and compatibility selection

Examples:

```sh
./GoodBoy -rom "game.gbc"                     # Automatic model
./GoodBoy -rom "game.gb" -model cgb           # CGB-C, compatibility mode for a DMG ROM
./GoodBoy -rom "game.gbc" -model cgb-e        # Later native CGB revision
./GoodBoy -rom "dual-mode.gbc" -model dmg     # DMG-B, original Game Boy hardware
./GoodBoy -rom "sgb-enhanced.gb" -model sgb2   # Super Game Boy enhancements
./GoodBoy -rom "test.gb" -model dmg-0         # Early DMG revision selection
./GoodBoy -rom "test.gb" -model dmg-c         # DMG-C revision selection
./GoodBoy -rom "game.gb" -model mgb           # Game Boy Pocket
./GoodBoy -rom "dual-mode.gbc" -model cgb -compat force
./GoodBoy -rom "dual-mode.gbc" -model cgb -compat dmg
```


| Physical model request | ROM advertises CGB support | ROM does not advertise CGB support |
| --- | --- | --- |
| `-model auto -compat auto` | CGB-C, native | DMG-B |
| `-model dmg -compat auto` | DMG-B (CGB-only games may not run) | DMG-B |
| Explicit DMG revision with `-compat auto` | Selected DMG (CGB-only games may not run) | Selected DMG |
| `-model mgb -compat auto` | MGB (CGB-only games may not run) | MGB |
| `-model sgb1 -compat auto` | SGB1 (CGB-only games may not run) | SGB1 |
| `-model sgb2 -compat auto` | SGB2 (CGB-only games may not run) | SGB2 |
| Explicit CGB model with `-compat auto` | Selected CGB, native | Selected CGB, compatibility |
| `-model auto -compat force` or `dmg` | CGB-C, compatibility | CGB-C, compatibility |
| Explicit CGB model with `-compat force` or `dmg` | Selected CGB, compatibility | Selected CGB, compatibility |

DMG-B and CGB-C are selected by the unqualified `dmg` and `cgb` aliases.
`-compat force` and `-compat dmg` cannot be combined with any explicit
DMG, MGB or SGB1/SGB2 model. The two overrides
differ only in the boot accumulator value, not physical hardware timing.
All native-CGB-only registers remain subject to compatibility-mode
access rules. GoodBoy reports the selected hardware and compatibility
override at startup.

See [Choosing the hardware model](#choosing-the-hardware-model) for
the equivalent GUI controls. Options are case-sensitive; select the model before loading
the ROM. There is no runtime hardware revision switch while a game is
running.

### General host pacing

| Switch | Default | Description |
| --- | --- | --- |
| `-max-recovery-overspeed PERCENT` | `15` | Maximum recovery overspeed, in whole percentage points above nominal speed. Accepts nonnegative decimal integers. Applies both offline and during multiplayer. |

The value is an **addition to 100%**, not the total emulation speed.
If supplied, the command-line option overrides the saved preference
for the current launch.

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
| `-bgb-listen IP:PORT` | Unset | Local IPv4 or bracketed IPv6 literal and port, e.g. `127.0.0.1:8765` or `[::1]:8765`. |
| `-bgb-connect HOST:PORT` | Unset | Remote hostname, IPv4 or bracketed IPv6 address and port. Mutually exclusive with `-bgb-listen`. |
| `-bgb-trace LEVEL` | `0` | 0 = off; 1 = link diagnostics and summaries; 2 = detailed serial/protocol events (omits routine continuous-clock packets); 3 = all packet tracing. |
| `-bgb-wire-offset-512 0 or 1` | `0` | 0 = ordinary wire timestamp origin; 1 = add a 512-second offset to the wire timestamp origin for rollover experiments. Does not advance or change the guest hardware clock. |

Do not specify `-bgb-listen` and `-bgb-connect` simultaneously. The connection
and handshake have separate 10-second deadlines; the listener itself has no
accept deadline.

For normal play, leave `-bgb-trace` and `-bgb-wire-offset-512` at their defaults.
Endpoints must contain a port from 1 to 65535. Listeners bind to a numeric
IPv4 or bracketed IPv6 address; connections also accept hostnames such
as `localhost:8765`. Hostname resolution takes place off the emulation
thread within the existing connection deadline.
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
Source formatting is LF line endings and tab indentation in C/C++ sources
as specified by [`.gitattributes`](.gitattributes) and [`.editorconfig`](.editorconfig).

Release automation, packaging scripts and redistributable fixtures remain
isolated on the [release-infrastructure branch](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure).
The workflow builds an explicitly requested source tag in a separate checkout;
do not merge the infrastructure branch into `master`. See its
[regression and release instructions](https://github.com/oppernerd/GoodBoy/blob/release-infrastructure/tests/README.md).

| Source | Responsibility |
| --- | --- |
| [src/cpu.cpp](src/cpu.cpp), [src/cpu_instructions.cpp](src/cpu_instructions.cpp) | CPU execution, instruction timing and bus operations |
| [src/clock_phase.h](src/clock_phase.h), [src/peripheral_clock.h](src/peripheral_clock.h) | Clock positions, event ordering and DMG peripheral dispatch |
| [src/hardware_model.h](src/hardware_model.h), [src/cgb_clock.h](src/cgb_clock.h), [src/cgb_peripheral_clock.h](src/cgb_peripheral_clock.h), [src/cgb_boot.h](src/cgb_boot.h) | Model selection, CGB CPU/dot domains, speed switching and boot handoff |
| [src/ppu.cpp](src/ppu.cpp) | LCD pipeline, RGB555 output, pixel generation and OAM behavior |
| [src/apu.cpp](src/apu.cpp), [src/apu_clock.h](src/apu_clock.h) | Audio channels, timing, mixing and PCM output |
| [src/memory_bus.cpp](src/memory_bus.cpp), [src/cart.cpp](src/cart.cpp) | Memory map, cached cartridge windows and battery persistence |
| [src/mbc1.h](src/mbc1.h), [src/mbc2.h](src/mbc2.h), [src/mbc3.h](src/mbc3.h), [src/mbc5.h](src/mbc5.h), [src/mmm01.h](src/mmm01.h) | Cartridge mapper control and banking (MBC30 shares MBC3) |
| [src/sgb.cpp](src/sgb.cpp), [src/sgb.h](src/sgb.h) | SGB1/SGB2 command receiver, palettes, attributes, border transfer/composition, masks and controller selection |
| [src/gb_camera.cpp](src/gb_camera.cpp), [src/gb_camera.h](src/gb_camera.h), [src/frontend_camera_ui.h](src/frontend_camera_ui.h) | Camera cartridge timing, sensor approximation, photo tiles and host input |
| [src/camera_album.cpp](src/camera_album.cpp), [src/camera_album.h](src/camera_album.h), [src/frontend_camera_album_ui.h](src/frontend_camera_album_ui.h) | Read-only Camera album format, slot ordering, preview and host PNG export |
| [src/mbc6.cpp](src/mbc6.cpp), [src/mbc6.h](src/mbc6.h) | MBC6 banking and shared flash adapter |
| [src/macronix_flash.cpp](src/macronix_flash.cpp), [src/macronix_flash.h](src/macronix_flash.h) | Shared Macronix flash command device, guest timing, state and persistence |
| [src/gb_memory.cpp](src/gb_memory.cpp), [src/gb_memory.h](src/gb_memory.h) | Nintendo Power G-MMC1 mapping and banking, MMC registers and game selection |
| [src/tama5.cpp](src/tama5.cpp), [src/tama5.h](src/tama5.h) | TAMA5 banking, battery RAM mailbox and MCU command decoding |
| [src/mbc7.cpp](src/mbc7.cpp), [src/mbc7.h](src/mbc7.h) | MBC7 serial EEPROM and accelerometer register device |
| [src/huc1.h](src/huc1.h), [src/huc3.cpp](src/huc3.cpp), [src/huc3.h](src/huc3.h) | Hudson cartridge banking, SRAM/IR selection, HuC3 MCU and alarms |
| [src/cartridge_infrared.cpp](src/cartridge_infrared.cpp), [src/cartridge_infrared.h](src/cartridge_infrared.h) | Shared cartridge optical endpoint, independent of CGB RP |
| [src/host_motion.h](src/host_motion.h) | SDL gamepad sensor selection, unit conversion and analog tilt mapping |
| [src/timer.cpp](src/timer.cpp), [src/dma.cpp](src/dma.cpp) | Guest divider/timer and OAM/VRAM DMA |
| [src/rtc.cpp](src/rtc.cpp), [src/rtc.h](src/rtc.h), [src/rtc_clock.h](src/rtc_clock.h) | Shared cartridge RTC, calendar progression, emulated-time accounting and versioned persistence |
| [src/cgb_infrared.h](src/cgb_infrared.h) | CGB RP optical envelope and lazy timing |
| [src/serial.cpp](src/serial.cpp), [src/link_bgb.cpp](src/link_bgb.cpp) | Guest serial hardware and BGB-compatible network transport |
| [src/gb_mobile.cpp](src/gb_mobile.cpp), [src/gb_mobile_profile.h](src/gb_mobile_profile.h) | Mobile Adapter protocol, redirected networking and persistent configuration |
| [src/cheats.cpp](src/cheats.cpp), [src/cheats.h](src/cheats.h), [src/frontend_cheats_ui.h](src/frontend_cheats_ui.h) | Offline cheat rules, per-ROM sidecar and manager |
| [src/host_pacing.h](src/host_pacing.h), [src/host_audio_pacing.h](src/host_audio_pacing.h), [src/host_audio_stretch.h](src/host_audio_stretch.h) | Host frame pacing and adaptive audio |
| [src/emulator_core.cpp](src/emulator_core.cpp), [src/frontend_session.cpp](src/frontend_session.cpp), [src/main.cpp](src/main.cpp) | Core integration, input, worker and SDL application lifecycle |
| [src/save_state.h](src/save_state.h), [src/state_storage.cpp](src/state_storage.cpp) | Versioned guest state serialization and nine-slot archive |
| [src/frontend_preferences.h](src/frontend_preferences.h), [src/frontend_settings_ui.h](src/frontend_settings_ui.h), [src/host_hotkeys.h](src/host_hotkeys.h) | Persistent GUI options, live bindings and hotkeys |
| [src/host_display.h](src/host_display.h), [src/gfx.cpp](src/gfx.cpp), [src/host_screenshot.cpp](src/host_screenshot.cpp) | Scaled LCD, runtime diagnostics and independent PNG output |
| [src/options.cpp](src/options.cpp), [src/options.h](src/options.h) | Command-line parsing, validation and shared startup configuration |
| [CMakeLists.txt](CMakeLists.txt) | Cross-platform build and automatic SDL3/ImGui dependency resolution |

The PPU and APU diagnostics are independent runtime windows in **View**.
The PPU viewer includes CGB VRAM bank selection and game palettes; the APU
viewer includes individual channel mute controls. Their affected quiet
paths are suspended only while diagnostics need the detailed data.
The optional `CORE_PPU_PIXEL_TRACE` remains a compile-time setting in
[src/emulator_core.h](src/emulator_core.h). Keep diagnostics and pixel
tracing disabled when measuring normal gameplay performance.

## Project

GoodBoy development builds on the original
[GoodBoy repository](https://github.com/TheDrudgerist/GoodBoy) and its
[oppernerd fork](https://github.com/oppernerd/GoodBoy). This README describes
the extended, clock-phase-based fork with DMG and Game Boy Color
emulation, host pacing and serial link implementation.
