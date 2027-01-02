# GoodBoy

> **Development documentation:** You are reading the documentation for the `master` branch, targeting GoodBoy 1.9.0. For released versions, see the corresponding README: [1.8.0](https://github.com/oppernerd/GoodBoy/blob/1.8.0/README.md) · [1.7.0](https://github.com/oppernerd/GoodBoy/blob/1.7.0/README.md) · [1.6.0](https://github.com/oppernerd/GoodBoy/blob/1.6.0/README.md) · [1.5.0](https://github.com/oppernerd/GoodBoy/blob/1.5.0/README.md) · [1.4.0](https://github.com/oppernerd/GoodBoy/blob/1.4.0/README.md) · [1.3.0](https://github.com/oppernerd/GoodBoy/blob/1.3.0/README.md) · [1.2.0](https://github.com/oppernerd/GoodBoy/blob/1.2.0/README.md) · [1.1.0](https://github.com/oppernerd/GoodBoy/blob/1.1.0/README.md) · [1.0.0](https://github.com/oppernerd/GoodBoy/blob/1.0.0/README.md).

GoodBoy is a Game Boy and Game Boy Color emulator with Super Game Boy
enhancement support and an SDL3 and Dear
ImGui desktop interface. Open games through the native file chooser,
select a Game Boy hardware revision, play using a keyboard or gamepad,
use save states, fast-forward, rewind, deterministic input movies, CPU and memory debugging, and runtime
diagnostics, connect a link cable or infrared over the network, or attach a
virtual Game Boy Printer, use Mobile Adapter GB services or direct P2P calls,
take and export photos using a Game Boy Camera cartridge, or configure Game Genie
and GameShark cheats —
no command-line options are required for ordinary gameplay.

GoodBoy is written in C++20 and maintained by oppernerd, building on
[GoodBoy by TheDrudgerist](https://github.com/TheDrudgerist/GoodBoy).
Its clock-phase-based core aims to reproduce hardware behavior, not
just match another emulator.

[Download](#download-and-getting-started) · [Build](#building-from-source) ·
[Features](#features) · [Configuration](#configuration) ·
[Testing](#accuracy-and-testing) · [Architecture](ARCHITECTURE.md) ·
[Roadmap](ROADMAP.md)

## Download and getting started


Download a stable build from [GitHub Releases](https://github.com/oppernerd/GoodBoy/releases).
The latest published release is [GoodBoy 1.8.0](https://github.com/oppernerd/GoodBoy/releases/tag/1.8.0); the feature descriptions below follow the development branch targeting 1.9.0.

| Platform | Package |
| --- | --- |
| Windows 64-bit | GoodBoy-1.8.0-windows-x64.zip |
| Windows 32-bit | GoodBoy-1.8.0-windows-x86.zip |
| Ubuntu 24.04 / compatible amd64 Linux | goodboy_1.8.0_amd64.deb |
| Other platforms and development builds | [Build from source](#building-from-source) |

On Windows, extract the complete ZIP and run GoodBoy.exe, keeping the
included SDL3 DLL and licenses beside it. On Linux, install the downloaded
package:

~~~sh
sudo apt install ./goodboy_1.8.0_amd64.deb
GoodBoy
~~~

Open a game with **File → Open ROM...** (Ctrl+O), drag and drop a ROM,
or start GoodBoy with its path. Hardware selection is automatic by
default. Select another model in **Emulation → Hardware for next
load/reset** and reset to apply it. Close GoodBoy normally to save
battery-backed data.

Use ROMs you are entitled to use. Games are not included. No external
boot ROM or firmware is required: GoodBoy recreates the selected
hardware's cartridge-entry state instead of executing the animated
boot sequence.

## Building from source

The production tree is a C++20 CMake project. Requirements:

- CMake 3.16 or newer (3.21+ for Visual Studio 2022).
- C++20 toolchain (MSVC, GCC or Clang), C compiler and platform
  development libraries.
- Git and internet access for the first dependency fetch.

CMake uses installed SDL3 3.2+ when available; otherwise it downloads,
checksum-verifies and builds pinned SDL3 3.4.0. It also fetches the
pinned Dear ImGui v1.92.5-docking commit. Both SDL_GPU and SDL_Renderer
backends compile by default. No separate SDK setup is normally needed.

### Windows

Install Visual Studio 2022 with **Desktop development with C++**,
Windows SDK and CMake tools. From PowerShell in the repository root:

~~~powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\GoodBoy.exe
~~~

For 32-bit Windows, use a separate build directory and replace
`-A x64` with `-A Win32`. The generated solution can also be opened
in Visual Studio; GoodBoy is the startup project. CMake copies
required SDL runtime and dependency licenses beside the executable.
Use --config Release with multi-configuration generators.

### Linux

Install the tools and dependencies. For Ubuntu 24.04:

~~~sh
sudo apt update
sudo apt install build-essential cmake git pkg-config ninja-build ca-certificates
~~~

If your distribution provides SDL3 3.2 or newer, install its
development package (e.g. libsdl3-dev). Otherwise install the
SDL3 build dependencies and let CMake build SDL3:

~~~sh
sudo apt install \
    libasound2-dev libpulse-dev libpipewire-0.3-dev \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev \
    libxi-dev libxss-dev libxtst-dev libxkbcommon-dev \
    libwayland-dev wayland-protocols libdecor-0-dev \
    libgl-dev libegl-dev libgles-dev libdrm-dev libgbm-dev \
    libdbus-1-dev libudev-dev libibus-1.0-dev libusb-1.0-0-dev zenity
~~~

~~~sh
cmake -S . -B build
cmake --build build --parallel
./build/GoodBoy
~~~

Single-configuration builds default to Release. Use
`-DCMAKE_BUILD_TYPE=Debug` to choose Debug. The normal desktop dialog
requires an appropriate SDL-supported backend (such as Zenity or a
desktop portal).

Install system-wide or in a user-local prefix:

~~~sh
sudo cmake --install build
# Alternatively, without elevated permissions:
cmake --install build --prefix "$HOME/.local"
~~~

The install includes the desktop entry, icons, required bundled runtime
and licenses. Ensure the chosen prefix's bin directory is on PATH.
The same basic source build commands can be used with macOS Clang;
macOS remains an unverified build target.

### Dependency and renderer overrides

- `-DCMAKE_PREFIX_PATH=/path/to/SDL3` points CMake at an existing SDL3 installation.
- `-DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON` forces the pinned SDL3 build.
- `-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui-1.92.5-docking`
  supplies a previously downloaded matching ImGui checkout.
- `--sdl-renderer` is a runtime option for the compatibility renderer.
  It is also selected automatically if GPU/viewports fail or on Wayland
  where the frontend cannot use independent platform viewports.

Use a fresh build directory when changing the generator, architecture
or dependency setup. See [release infrastructure](https://github.com/oppernerd/GoodBoy/tree/release-infrastructure)
for automated native builds and packaging.

## Features

### Hardware and emulation

| Model | Hardware |
| --- | --- |
| DMG-0, DMG-A, DMG-B, DMG-C | Original Game Boy revisions |
| MGB | Game Boy Pocket |
| SGB1, SGB2 | Super Game Boy (original NTSC and second revision) |
| CGB-0, CGB-A, CGB-B, CGB-C, CGB-D, CGB-E | Game Boy Color revisions |

Automatic selection uses the cartridge header: DMG-B for monochrome games,
CGB-C for color games. Choose another revision under **Emulation → Hardware
for next load/reset**. CGB compatibility mode retains CGB hardware while
disabling native color features; **Force DMG identity** additionally sets A
to 01h. Use an actual DMG model when testing monochrome hardware behavior.

The core models instruction and bus timing, interrupts, HALT/STOP, timers,
DMA, LCD fetch and interrupt phases, sound channels and CGB speed switching.
All revisions use the shared scheduler; RTC-equipped cartridges share the
same clock and persistence infrastructure. See [ARCHITECTURE.md](ARCHITECTURE.md).

### Desktop, display, sound and controls

The SDL3 desktop offers native ROM selection, drag-and-drop, recent ROMs,
fullscreen, 2×–6× window presets and custom sizing.
**File → Open ROM with patch...** selects a ROM followed by an IPS or BPS
patch. The patch is applied in memory before cartridge detection and boot;
neither input file is modified. BPS verifies the source, target and patch
CRCs. IPS has no source checksum, so select the correct ROM revision.
Source ROMs, patch files and expanded images are limited to 64 MiB.
Malformed patches and invalid resulting ROMs are rejected before replacing
the running game.
The ordinary mapper-specific ROM size limits still apply.
Reset reapplies the selected patch. To reopen a variant, explicitly select
its ROM and patch again; the ordinary recent-ROM and library entries open
unpatched ROMs. The window title identifies the selected patch.
Per-ROM preferences and portable state/movie compatibility use the
effective image identity. Patched sidecars live under
`game.gb.patches/<identity>/` beside the base ROM, with the usual filenames
(`game.sav`, `game.gb.rtc`, `game.gb.state`, etc.). No patched ROM file is
created. Identical effective images from the same base path intentionally
share a variant directory; unpatched data remains separate.
**File → ROM library...** indexes user-selected folders recursively for
`.gb` and `.gbc` files, with title and filename search, hardware filters,
and last-played sorting. Add or remove folders and refresh the index without
changing the files. Duplicate and moved ROMs share identity-based history,
while each launch retains its own original save-file path. Folder settings
and history are stored in the normal configuration; no online service is used.
The game image preserves
aspect ratio and uses nearest-neighbor sampling. DMG display palettes include
original, classic green, grayscale, amber, ice and Game Boy Light;
they do not alter guest hardware behavior. Audio uses paced stereo output
with volume and mute controls.
**File → Save screenshot** exports a numbered PNG beside the ROM.
Global settings are maintained through **Settings → Preferences...**.
**Settings → Per-ROM preferences...** optionally overrides window mode and
size, palette, controls and hardware selection for the loaded ROM, keyed
by its identity rather than filename. **Reset to global defaults** removes
its overrides; hardware changes take effect on load/reset. Global preferences
remain editable while a ROM is loaded; changing global defaults does
not overwrite active ROM overrides.
Windows supports optional current-user ROM associations; Linux installs
desktop/MIME icons without changing the default handler.

| Game Boy input | Keyboard | Gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad or left stick |
| A / B | A / S | South / east face buttons |
| Start / Select | Enter / Space | Start / Back |

| Action | Default shortcut |
| --- | --- |
| Open ROM | Ctrl+O |
| Save / load state | F2 / F3 |
| Pause / resume | F5 |
| Frame advance | F6 |
| Rewind (hold) | F7 |
| Reset | F8 |
| Fullscreen | F11 |
| Screenshot | F12 |
| Fast-forward | Tab |
| Select state slot 1–9 | Ctrl+1–9 |

Configure keyboard, controller, rumble, multiple bindings and independent
hotkeys in Preferences. Gamepad hotkeys are unbound by default. MBC7 tilt
can use a supported accelerometer or two assigned stick axes.

### Cartridges and persistence

| Controller | Features |
| --- | --- |
| ROM-only, ROM + RAM | Standard cartridges |
| MBC1 / MBC1M, MBC2 | Banking, multicarts and cartridge RAM |
| MBC3 / MBC30 | Banking, battery SRAM and RTC |
| MBC5 | Large ROM/SRAM banking, rumble |
| MBC6 | Independently banked ROM/flash and SRAM windows; persistent writable flash |
| MBC7 | Accelerometer, serial EEPROM and rumble |
| MMM01 | Menu-first or physical-order multicart dumps; reset returns to menu |
| HuC1 / HuC3 | Cartridge IR; HuC3 calendar, MCU, alarm and bounded programmable tones |
| TAMA5 | 32-byte battery RAM, TC8521 calendar and register pages |
| TPP1 1.0 | Extended header, up to 1 GiB ROM, 2 MiB SRAM, shared week-based RTC and optional rumble; no writable flash |
| Nintendo Power GB Memory (G-MMC1) | Menu/game mapping and writable 1 MiB flash |
| Game Boy Camera | Capture registers, image processing, SRAM album and export |

For GB Memory, place the genuine 128- or 256-byte mapping dump beside
the ROM with the same stem and `.map` extension. If absent, recognized menu
dumps or standalone games whose names include (NP), (Nintendo Power) or
(GB Memory) can infer a functional map. A malformed existing map is an error.
Original ROMs and map files are never rewritten.

| Sidecar example | Contents |
| --- | --- |
| `game.sav` | Raw battery SRAM or EEPROM |
| `game.gb.rtc` | Shared versioned RTC record (GBR v3) |
| `game.gb.flash` | Writable MBC6/GB Memory flash |
| `game.gb.flash.inferred` | Flash associated with an inferred GB Memory map |
| `game.gb.state` | Nine save-state slots and timestamp metadata |
| `game.gb.cheats` | Per-ROM cheat list |

**File → Battery-save backups...** (also available from the ROM library)
creates timestamped, checksummed `.gbbackup` archives in the selected ROM's
`.backups` directory. Backups contain existing SRAM/EEPROM, RTC and writable
flash, including explicit absence of applicable files. Close the ROM and
disconnect link devices before creating or restoring a backup; also close
other instances using the same saves. Restore checks ROM identity, mapper
layout and payloads, creates a safety backup before replacement, and leaves
ROMs, genuine maps, save states and cheats untouched. An absent file in a
backup is restored as absent. Original RTC timestamps are retained so the
normal RTC loader handles offline catch-up. Backups can be copied elsewhere
and opened for the same ROM identity; keep original ROMs and maps separately.
In the backup manager, select the base ROM and its IPS/BPS patch to
manage a patched variant, or clear the patch to manage the original.
Save-state archives are not included. Use separate ROM directories for
simultaneous instances with independent saves.

**File → Save battery data now** writes the loaded cartridge's existing
battery files without closing the ROM. It is available at offline, complete
frame boundaries, including manual pause. After rewinding, first complete a
forward frame. Automatic checkpoints can be enabled in global Preferences
(Emulation) with `BatteryCheckpointSeconds` (1–600 seconds, 0 = off). They
run only during normal forward gameplay without link devices or input movies;
a failed write suspends automatic checkpoints until a successful manual save,
a changed interval or a new cartridge session. Checkpoints use the ordinary
battery writers, not save-state archives or `.gbbackup` files. They reduce
the time between writes but do not replace separate backups.

HuC3 preserves the remaining delay of
supported alarms in a terminated list when the guest sets its calendar;
unknown extended formats and unrepresentable dates are left unchanged.
MBC7 EEPROM retains completed non-streaming commands until chip-select falls.
TAMA5 minute/hour reads use atomic latches invalidated by shared RTC carries.
HuC3 command deadlines and tone duration/pitch account for SGB1's faster
guest clock. Exact MCU service delays and tone tempo, MBC7 sensing and some
flash timings remain approximations. G-MMC1 does not emulate a mapped
game's separate cartridge RTC or special hardware.

### Save states, rewind, fast-forward and RTC

Save/load at completed frame boundaries with all links disconnected.
States must match the ROM, physical model and compatibility mode. They
include cartridge RAM; restoring a state can affect subsequent battery
saves. **Emulation → Save states → Manage slots...** shows occupancy,
timestamps and read-only framebuffer previews extracted from the states.
**Export slot...** writes a compatible saved slot to a new `.gbstate` file
with its original timestamp when available. **Import into slot...** validates
that file against the loaded ROM and hardware configuration and inserts it
into the selected slot without loading it. Occupied slots need explicit
confirmation; a changed destination is rejected. Other slots, live RTC,
battery files and rewind history are not changed by the transfer. Portable
files use the same GBSA format with one populated guest slot and no extra
thumbnail data; original local archives remain compatible. Use a new export
filename rather than overwriting an existing file.

The GBSA v2 archive retains nine guest slots plus a reserved metadata
entry; older v1 archives remain readable and upgrade on save. Previous
versions that support only v1 cannot read v2. The guest-state schema
version is unchanged. TAMA5 can append optional
read-latch data; this version reads older states without it. Older builds
may reject states containing the new data. Cross-release state compatibility
is not guaranteed.

Frame advance is offline. Fast-forward runs at 2×–16× (muted), with a hold
or toggle shortcut. Enable rewind history in Preferences for up to 30
seconds within a 128 MiB memory cap.

| RTC preference | Default | Effect |
| --- | --- | --- |
| Keep RTC running while paused | Off | Settle idle wall-time when resuming |
| RTC follows fast-forward speed | On | Disable to retain normal real-time speed |
| Restore RTC when loading or rewinding | Off | Enable to restore historical calendar and divider; otherwise retain the live clock |

Offline battery-clock catch-up and guest latches remain supported.
RTC advancement and persistence are shared by all clocked cartridges.

### Deterministic input movies

Record an offline `.gbmovie` through **Emulation → Input movie**.
The file contains the model/ROM identity, initial guest state (including
SRAM/RTC), ordered guest-frame input changes, and a final state checksum.
SGB movies include four controller masks. MBC7 movies include the exact
encoded X/Y motion sample per frame. Camera movies embed one normalized
128 × 112 luminance image (14,336 bytes) from the test card or an imported
image; this source is fixed for the duration of a movie.
Play the recording with the same ROM/model; live input is ignored and
the final state is verified. Digital-only v1 and MBC7 v2 movies remain
readable; static Camera movies use v3.
**Stop playback / return** restores the original pre-playback guest state
and live RTC. Playback does not commit its SRAM or clock to the battery files.

**Emulation → Input movie → Inspect movie...** opens an existing movie
without loading a ROM or starting playback. Review the ROM and hardware
identity, guest-frame duration, ordered input transitions or SGB masks,
raw MBC7 samples and the embedded static Camera image. The inspector
checks the file structure and checksum; verification of the final guest
state still requires playback with a matching ROM and configuration.
Structural compatibility does not guarantee matching final hashes across
emulator versions.

For automated verification, run `GoodBoy --verify-movie "recording.gbmovie" "game.gb"`.
GoodBoy selects the movie's recorded hardware and compatibility mode, uses
the normal playback worker without real-time host pacing, and exits without
opening the GUI, audio or links. The ROM must match the recorded effective
ROM bytes. No battery saves, RTC files, state slots or preferences are
loaded or written by verification. Output is one JSON line with the status,
completed and total frame counts, expected and actual 64-bit state digests
(or null if unavailable), and an error on failure. Exit code 0 means the
entire movie completed and the final digest matched; 1 means verification
did not succeed. Optional `--model` and `--compat` assert the recorded
configuration rather than override it (`--model auto` uses the recorded model).

Disconnect links and disable cheats, armed debug tracing and RTC while paused
before recording. State operations, reset, rewind, fast-forward and
external input are restricted during a movie. Live webcam sources and
writable-flash cartridges are excluded. Camera source changes are
disabled until the movie stops; playback restores the previous source.

### Game Genie and GameShark

Open **Emulation → Cheats...**, add codes, then enable **Enable cheats for
this session**. Up to 128 codes are saved per ROM; the master toggle starts
disabled on ROM load/reset.

- **Game Genie:** six or nine hexadecimal digits (hyphens optional);
  substitutes ROM reads, optionally conditional on their original value.
  Writable flash is excluded.
- **GameShark:** eight hexadecimal digits. Type 01 freezes ordinary
  mapped SRAM, WRAM or HRAM; 80–8F select physical ordinary SRAM banks,
  and 90–97 select native CGB WRAM banks. Registers and special devices
  cannot be frozen. Enabled writes occur once per forward frame without
  adding guest bus cycles.

Cheat rules are host settings, not save-state data. Changing rules clears
rewind history; incompatible online operations are blocked.
Original ROM files are not changed.

### Debugger and diagnostics

Open independent debug windows through **View**:

| Viewer | Functions |
| --- | --- |
| CPU debugger | Registers, mapped/physical ROM-bank disassembly, conditional or unconditional address/bank breakpoints, run-to-address/cursor, instruction stepping and CALL/RST step-over, RGBDS `.sym` labels and instruction trace/export |
| Memory viewer | Hex/ASCII, CPU address space, ROM/SRAM/VRAM/WRAM banks, paused backing-RAM edits, read/write watchpoints, named watches, value search/refinement, memory snapshots and comparison |
| PPU diagnostics | LCD registers, VRAM, tiles, palettes, sprites and FIFO/source visualization |
| APU diagnostics | Channel/timing information, waveform and per-channel audio monitor mute |
| Serial monitor | Standalone serial output, auto-scroll, copy and clear |

Breakpoints stop before dispatch; watchpoints stop after the matching
dispatch. Debugger reads are side-effect-free, RAM edits are not CPU bus
transactions, and dynamic registers may be shown as unknown. Execution
debugging is offline-only at normal speed. In the CPU debugger, enter a label
or hexadecimal `BANK:ADDR` and choose **Go (bank)** to disassemble physical ROM
without changing the mapper; **Go (mapped)** follows the CPU address space.
While manually paused, **Run to input** or a disassembly row's **Run** button
resumes through the ordinary scheduler until the selected address/bank.
**Step over** is available for a stable CALL (including conditional CALL) or
RST; it stops at the fall-through PC in the original bank with the original
SP. Persistent breakpoints and memory watchpoints can stop the run earlier.
Pause or **Cancel run** to abandon a target that is not reached. Other
opcodes use **Step instruction**. The trace captures up to
65,536 retired instructions and exports only on request. A partial-frame
stop clears rewind; complete a frame before saving.

In **View → Memory viewer → Memory snapshots**, pause offline, select
mapped memory or a physical bank in the hex viewer, and capture an
inclusive address range or the whole selected physical bank into A or B.
Compare identical ROM/hardware/range/bank selections, including mapped
bank changes and availability changes; `??` is never treated as zero.
Export either copy as a numbered text file beside the originating ROM.
The captures remain host-only, including across reset or ROM close, and
are not part of save states or rewind.

The **View → Serial monitor** window retains the latest 64 KiB of
standalone serial output, including while the window is closed. Binary
bytes are displayed as hexadecimal escapes. Output is redirected from
the desktop console; an attached BGB, Printer or Mobile Adapter endpoint
continues to receive its own serial traffic. The log is host-only and is
not restored by save states or rewind.

**View → Link diagnostics** shows read-only BGB, infrared, Printer and
Mobile Adapter connection/attachment status, protocol progress, counters
and the most recent disconnect or error. It uses existing worker snapshots
and never services the transport or advances guest time. Diagnostics remain
host-only, including when the window is closed; completed sessions retain
their last observations until a new session begins. Mobile diagnostics
exclude credentials, phone numbers, profile data and packet contents.

### Super Game Boy

Select SGB1 or SGB2 before loading/resetting an enhanced game. Both support
guest palettes, screen attributes, downloaded 256 × 224 borders, screen
masks and up to four local controllers. State and rewind include SGB
command, border and palette data. SGB1 uses the original NTSC 4,295,454 Hz
guest cadence and SGB2 uses 4,194,304 Hz; RTC rate is independent.
Transfer commands capture the next complete raster, independently of the
subsequent transfer hold. This also fixes the black screen in Momotarou
Collection 2 on both SGB models.

For games supporting extended SNES buttons, enable **Extended SGB
controller** and bind X/Y/L/R. A real second gamepad takes priority.
SGB1 has no external link port. This is SGB command-level support, not full
SNES execution, SNES audio, BIOS menus, built-in border art or PAL timing.

### BGB-compatible serial link

Choose **Link → Listen...** on one instance and **Link → Connect...** on
the other. For loopback, use `127.0.0.1:8765`; across a LAN, listen on
the local numeric address and connect to the listener's address or
hostname. IPv6 literals use brackets, for example `[::1]:8765`.
GoodBoy can link with BGB, with either emulator listening.

The TCP role is independent of the guest serial clock role. Both peers
must resume after a pause. The status shows connection state and local
request-to-reply latency, not pure network RTT. Disconnect before
offline state, rewind, fast-forward or execution debugging operations.
See [BGB-protocol.md](BGB-protocol.md).

### Infrared communication

Native CGB and HuC1/HuC3 cartridge IR share a timestamped virtual optical
medium while retaining their receiver models. Use **Link → Infrared →
Listen... / Connect...**, e.g. `127.0.0.1:8766` locally. DNS and IPv6 are
supported. Infrared uses its own protocol and is exclusive of other link
devices. Synchronization follows the pause/RTC policy. Analog receiver
and propagation characteristics are nominal. See [LINK-IR.md](LINK-IR.md).

### Game Boy Printer

Choose **Link → Connect Game Boy Printer** and use the game's print menu.
The preview retains up to 32 paper images; export numbered 160-pixel-wide
PNGs beside the originating ROM. Closing the preview does not disconnect
the device; reconnecting or replacing a game does not clear paper history.
Export before quitting. Packet and idle timeouts, busy status and print/feed
durations use guest timing rather than wall time. Physical motor and paper
movement durations are approximate.

### Mobile Adapter GB

The virtual blue Mobile Adapter GB supports Japanese mobile games on
native CGB hardware. Games can access a compatible replacement service
or communicate directly with another Mobile Adapter through P2P calls.
The original commercial mobile infrastructure is not required.

1. Disconnect other devices and choose **Link → Mobile Adapter GB → Connect...**.
   You can attach it before loading a ROM. A native CGB game sees the
   adapter from startup; loading a ROM in an incompatible hardware or
   compatibility mode automatically disconnects it. A failed ROM load retains
   the attachment; closing a loaded ROM disconnects the adapter.
2. Select a connection mode:

   | Mode | Setup |
   | --- | --- |
   | Replacement server (default) | Enter an IPv4 address or hostname (e.g. `localhost`) and optional destination-port override. |
   | Direct ISP access | Enable **Use guest DNS and destinations (direct mode)**. |
   | P2P with ISP access | Enable **Allow direct P2P phone calls** and select either replacement-server or direct ISP access. |
   | P2P only | Enable **Allow direct P2P phone calls** and **P2P only (no ISP or replacement server)**. No service endpoint is needed. |

3. For services that require an account, configure the DION ID, email
   address and SMTP/POP3 server names. **Save & Connect** persists
   changed settings; **Connect** uses the existing profile. Enter
   passwords in-game.
4. Reset the game if it detects the adapter at boot. Native CGB reset
   retains attachment and EEPROM but ends any active call or connection.

Redirect mode routes valid guest DNS and TCP/UDP destinations to the
selected IPv4 address. A hostname is resolved at first guest ISP login
and pinned. Direct ISP mode honors guest IPv4 destinations and DNS;
**Mobile online** indicates virtual ISP login, not necessarily a
reachable destination. Other link devices and offline execution tools
are exclusive of the adapter; live connections are not serialized into save
states or rewind.

The versioned `mobile-adapter.eeprom` file is saved in the configuration
directory and persists all 256 bytes of guest EEPROM, with a header and
checksum. **Configure...** permits editing independently; **Restore defaults**
resets the EEPROM. Keep the profile private.
Host endpoint/port, direct-mode and P2P choices are not saved.

#### Direct P2P calls

P2P does not need REON, a DION account or a virtual ISP login. Enable P2P
on both instances, then use one game's incoming-call/listen option and
the other's outgoing-call option. For a local test with two instances
on the same computer, dial `127000000001` from the caller.

The phone number represents an IPv4 address as four three-digit octets,
so `192.168.1.25` becomes `192168001025`. Direct connections use TCP
port 1027 on the listening computer, independently of any ISP
destination-port override. Across a LAN, dial the listener's IPv4
address and allow inbound TCP 1027 in its firewall if needed. The
listener opens the port only when the game requests an incoming-call
wait. **Mobile P2P listening** and **Mobile P2P call** indicate these
states; **Mobile online** remains specific to ISP connections.

Use only trusted ROMs and peers: P2P permits direct guest-selected
connections and inbound calls, even if ISP traffic is redirected to a
replacement server. P2P-only mode does not provide web or email service.
Mobile IPv6, P2P relay servers and the GBA 32-bit adapter mode are not
implemented.

#### REON and Mobile Trainer email compatibility

[REON](https://github.com/REONTeam/reon) was verified locally on Windows
with Mobile Trainer web browsing and email and the Net de Get server
catalogue. The Inbucket 3.1.1 development mail setup can store messages
without a standalone Date: header; Mobile Trainer can then hang while
checking a successfully retrieved message.

Configure the mail server or SMTP ingress relay to insert a valid Date:
header from receipt time **only if missing**, preserving other headers,
encoding and message bytes. Let the server calculate POP3 message sizes
from corrected data. Back up affected existing mail before removing it
from the test inbox. GoodBoy intentionally does not rewrite SMTP/POP3
data. For a local REON setup, connect to `127.0.0.1` without a port override
so SMTP and POP3 can use 25 and 110.

For troubleshooting set `GOODBOY_MOBILE_TRACE` to a new unused filename
before launching. The metadata-only trace distinguishes attachment,
reset, serial rebinding and DNS events without logging raw credentials
or message text. Unset the variable afterward, including in an IDE
inherited environment.

### Game Boy Camera

Load a Camera ROM and choose **View → Game Boy Camera input** for a test
card, an imported BMP (PNG with SDL 3.4+) or a compatible live camera.
Live capture is opt-in and stops when the input window closes.
Select the test card or import an image before starting a deterministic
input movie; the movie embeds the normalized image, not its filename,
and preserves any capture already in progress. Digital banking, exposure/
capture timing, threshold matrix and 2bpp output are emulated; sensor and
edge response are approximations. Sensor processing applies relative
five-bit gain and signed output-level offset after edge/filter processing
and before clipping; it is not an absolute analog calibration.

Use **View → Game Boy Camera album** offline at normal speed to view
photos in current SRAM, or open a standalone raw 128 KiB Camera save.
Export selected photos as native 128 × 112 four-shade PNGs or the
complete album as a contact sheet. The album viewer validates both
index copies and is read-only; it does not repair saves or recover
deleted photos. Exports are numbered beside the save.

GoodBoy targets Game Boy, Game Boy Color and supported Super Game Boy
commands, not GBA or full SNES emulation. Analog behavior and unmeasured
silicon details remain subject to further validation.

## Configuration

| Platform | File |
| --- | --- |
| Windows | `goodboy.ini` beside GoodBoy.exe |
| Linux | `$XDG_CONFIG_HOME/goodboy/goodboy.conf`, default `~/.config/goodboy/goodboy.conf` |
| Other platforms | `goodboy.conf` beside the executable |

The same INI syntax applies everywhere. Preferences maintains these files
automatically; edit them while GoodBoy is closed. Omitted keys retain
defaults, repeated actions provide aliases, and `None` disables an action.
Modifiers match exactly. The full annotated configuration is
[goodboy.conf.example](goodboy.conf.example).

Example with alternative Z/X buttons, gamepad bindings and rewind enabled:

```ini
[keyboard]
A = Z
B = X
Start = Return
Select = Space
Right = Right
Left = Left
Up = Up
Down = Down

[joypad]
A = south
B = east
Right = dpright
Right = leftx+
Left = dpleft
Left = leftx-
MotionX = rightx
MotionY = righty
Rumble = 50

[gamecontrollerdb]
# File = gamecontrollerdb.txt

[options]
WindowScale = 6
Volume = 100
DMGPalette = original
FastForwardSpeed = 2
FastForwardToggle = 0
FastForwardRTC = 1
MaxRecoveryOverspeed = 15
RewindSeconds = 10
BatteryCheckpointSeconds = 0
RTCWhilePaused = 0
RTCStateRestore = 0
ToastNotifications = 1

[debug_windows]
CPU = 220,220
Memory = 280,280

[hotkeys.keyboard]
Pause = F5
FrameAdvance = F6
SaveState = F2
LoadState = F3
FastForward = Tab
Rewind = F7

[hotkeys.gamepad]
# Optional; leave empty for no gamepad hotkeys.
```

Avoid assigning the same input to a guest action and an emulator shortcut.

### Command-line options

The GUI needs no launch arguments. For scripted launches:

```sh
GoodBoy -rom "game.gb" -model dmg-0
GoodBoy -rom "game.gbc" -model cgb-e
GoodBoy -rom "game.gb" -model sgb1
GoodBoy -bgb-listen 127.0.0.1:8765
GoodBoy -bgb-connect localhost:8765
GoodBoy --sdl-renderer
GoodBoy --verify-movie "recording.gbmovie" "game.gb"
GoodBoy -help
```

A single positional ROM path also works. Use `-model auto` for automatic
selection. Other options include `-compat auto|force|dmg`,
`-motion auto|sensor|stick|off` and `-allow-invalid-header` for diagnostic
ROMs. Run `GoodBoy -help` for all options; Windows Release builds reuse an
existing console. In PowerShell, if needed:
`Start-Process .\GoodBoy.exe -ArgumentList "-help" -NoNewWindow -Wait`.

For movie verification on Windows, wait for the GUI-subsystem executable
and redirect its output:

```powershell
$p = Start-Process .\GoodBoy.exe -ArgumentList '--verify-movie "recording.gbmovie" "game.gb"' -Wait -PassThru -RedirectStandardOutput result.json
Get-Content result.json | ConvertFrom-Json
$p.ExitCode
```

## Accuracy and testing

The full local reference matrix covers **58,522 ROM/model cases**, with
**51,986 positive results, 6,536 correct negatives, and no unexpected
passes or failures** (100% reference agreement). The 1.8.0 feature freeze
and full Windows regression suite passed against this established matrix.
The detailed counts are retained from the corrected 1.6.0 audit; see
[TESTING.md](TESTING.md) for result provenance. The matrix includes post-rescore
numeric, image, audio and register results, and exact endpoint-reference
checks when no independently decoded result is available.

Each cell below is **correct / incorrect** (correct includes documented
expected failures). AGE, GBMicrotest and SameSuite include both pinned
published and rebuilt variants. These are local results, not the narrower
release CI fixture count.

### Monochrome hardware

| Suite | DMG-0 | DMG-A | DMG-B | DMG-C | MGB | SGB1 | SGB2 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AGE | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 |
| Blargg | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 |
| Bully | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| CGB Acid Hell | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| CGB Acid2 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| DMG Acid2 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Gambatte | 2,320 / 0 | 2,320 / 0 | 2,320 / 0 | 2,320 / 0 | 2,320 / 0 | 2,320 / 0 | 2,320 / 0 |
| GBMicrotest | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 |
| Little Things GB | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 |
| MBC3 Tester | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Mealybug | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 |
| Mooneye | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 |
| Mooneye (Wilbertpol) | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 |
| RTC3Test | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| SameSuite | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 |
| Scribbltests | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 |
| Strikethrough | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Turtle Tests | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 |
| **Total** | **3,946 / 0** | **3,946 / 0** | **3,946 / 0** | **3,946 / 0** | **3,946 / 0** | **3,946 / 0** | **3,946 / 0** |

### Color hardware

| Suite | CGB-0 | CGB-A | CGB-B | CGB-C | CGB-D | CGB-E |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| AGE | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 | 97 / 0 |
| Blargg | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 | 57 / 0 |
| Bully | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| CGB Acid Hell | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| CGB Acid2 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| DMG Acid2 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Gambatte | 3,524 / 0 | 3,524 / 0 | 3,524 / 0 | 3,524 / 0 | 3,524 / 0 | 3,524 / 0 |
| GBMicrotest | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 | 1,026 / 0 |
| Little Things GB | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 |
| MBC3 Tester | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Mealybug | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 | 35 / 0 |
| Mooneye | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 | 115 / 0 |
| Mooneye (Wilbertpol) | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 | 121 / 0 |
| RTC3Test | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| SameSuite | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 | 156 / 0 |
| Scribbltests | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 | 8 / 0 |
| Strikethrough | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 | 1 / 0 |
| Turtle Tests | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 | 2 / 0 |
| **Total** | **5,150 / 0** | **5,150 / 0** | **5,150 / 0** | **5,150 / 0** | **5,150 / 0** | **5,150 / 0** |

All 60,230 retained endpoint comparisons and 39,360 rescore comparisons
in the reference report match. The final 1.8.0 feature snapshot also
reproduced all 10,608 pinned release fixtures and 120 quiet-path
comparisons; focused state, RTC, debugger, peripheral and movie checks
are separate from the table. This is a regression and model-expectation metric,
not a claim of perfect hardware accuracy. Tests, exclusions, evidence,
mislabeled older tests and the full raw/expected matrix are described in
**[TESTING.md](TESTING.md)**.

For implementation details see [ARCHITECTURE.md](ARCHITECTURE.md);
for future development see [ROADMAP.md](ROADMAP.md).

## Project

GoodBoy development builds on the original
[GoodBoy repository](https://github.com/TheDrudgerist/GoodBoy) and its
[oppernerd fork](https://github.com/oppernerd/GoodBoy). This README describes
the extended, clock-phase-based fork with DMG and Game Boy Color
emulation, host pacing and serial link implementation.
