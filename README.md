# GoodBoy

GoodBoy is a Game Boy and Game Boy Color emulator written in C++20 with an
SDL3 and Dear ImGui desktop frontend. Maintained by oppernerd, it is a fork of the original
[GoodBoy by TheDrudgerist](https://github.com/TheDrudgerist/GoodBoy).

The project aims to reproduce how the hardware works, not merely how it
appears to work from a game's perspective. It combines an explicit
clock-phase architecture, hardware research informed by netlists and
reference tests, and optimizations that preserve the timing model.

GoodBoy targets the original monochrome Game Boy and all six CPU-CGB
revisions (0, A, B, C, D and E). DMG-CPU B is the default monochrome
model and CGB-C is the default Color model. DMG-0/A/B/C are selectable
physical revisions. DMG-0 has a distinct launch-firmware post-boot
state; DMG-A/B/C share the established DMG initialization, including
header-checksum-dependent AF flags. DMG-C also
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

## Features

| Subsystem | Support |
| --- | --- |
| Hardware | DMG-0/A/B/C selection, DMG-0 launch-firmware handoff, shared DMG timing core; CGB-0/A/B/C/D/E selection, native Color and CGB compatibility modes, automatic ROM-header detection |
| CPU | SM83 instruction set, interrupts, HALT and STOP, intra-cycle bus timing, CGB KEY1 speed switching and held CPU states |
| PPU | 160 × 144 LCD, background/window/sprites, pixel FIFO, variable mode lengths, STAT/LY/LYC phases; CGB 15-bit RGB, 8 BG + 8 OBJ palettes, automatic boot-ROM compatibility colorization, tile attributes, priority, flips and VRAM banking |
| APU | Two pulse channels, wave and noise, frame sequencer, sweep, envelopes, wave RAM, stereo mixing and filtering; CGB PCM12/PCM34, speed-domain timing and revision-dependent channel behavior |
| Memory/DMA | DMG memory map and OAM corruption; CGB 32 KiB banked WRAM, 16 KiB banked VRAM, HDMA/GDMA, bus arbitration with OAM DMA, no DMG OAM corruption on physical CGB |
| Timer | DIV/TIMA/TMA/TAC, divider edges, reload/interrupt timing; CGB speed-switch divider/reset phases and interrupt acknowledge behavior |
| Cartridges | ROM-only, ROM + RAM, MBC1 (including MBC1M multicarts), MBC2, MBC3, MBC30, MBC5, MBC7, HuC1 and HuC3 |
| Persistence | Battery-backed cartridge RAM, serial EEPROM and versioned persistent RTC state (MBC3/MBC30 and HuC3) |
| Rumble | MBC5 rumble cartridges, with output to compatible SDL gamepads |
| Serial | Internal and external clocks, serial IRQs, CGB fast serial and double-speed timing; networked link cable using the BGB protocol |
| Infrared | Native CGB RP register, LED, receiver envelope and self-reception; independent HuC1/HuC3 cartridge infrared with core optical input/output hooks |
| Audio output | 48 kHz stereo output, adaptive pitch-preserving playback, crossfaded catch-up recovery and approximate HuC3 cartridge alarm/buzzer output |
| Input | Keyboard, SDL3 gamepads, optional custom controller database, configurable bindings, accelerometer and configurable analog-stick tilt for MBC7 |
| Desktop frontend | ROM open/close/recent, offline pause/resume, power-cycle reset, hardware/compatibility choices, BGB link controls, resizable integer-scaled LCD and live hardware/link status |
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
- Infrared receiver timings are a deterministic nominal envelope, not a
  calibrated analog optical simulation. The core exposes optical input
  and output hooks; there is no IR network transport or user-facing IR
  device setting. BGB networking carries the serial link, not infrared.
- Specialty cartridge behavior is modeled within available hardware
  evidence: MBC7 sensor calibration and EEPROM programming time,
  Hudson optical behavior, HuC3 MCU service latency and buzzer output
  have not been comprehensively measured. Custom HuC3 tone playback
  and extended calendar alarms are not implemented.
- Cartridge controllers beyond the supported list (including MBC6,
  MMM01, Pocket Camera and TAMA5) are not implemented. SGB enhancements
  and GBA hardware/timing are not supported targets.

For cartridge-specific behavior, validation and known limitations, see
[the integration tests](TESTING.md#integration-tests). The same
cartridge-loading interface is used for every supported mapper.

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
- Internet access for the first build to download Dear ImGui and, if necessary, SDL3.

**SDL3 is managed automatically.** CMake first looks for an installed SDL3
package compatible with version 3.2 or newer. If it cannot find one, it
downloads the official SDL3 3.4.0 release, verifies its pinned SHA-256
checksum, and builds SDL3 as part of the same project. Subsequent builds in
the same build directory reuse the downloaded source and build artifacts.
There is no need to download an SDK, copy headers or configure library
paths by hand.

**Dear ImGui is also managed automatically.** CMake downloads and
SHA-256-verifies Dear ImGui v1.92.5 and builds its SDL3 platform and
SDL_Renderer3 backends into GoodBoy. It uses the same SDL renderer as the
LCD: no additional graphics SDK, runtime DLL or GUI toolkit is needed.
CMake caches the download in the build directory. For an offline build
using a previously obtained copy of the exact release, CMake accepts
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui-1.92.5`.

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

The last command opens the frontend; use **File → Open ROM** (Ctrl+O) to choose a cartridge. If you prefer the Visual Studio
IDE, open the CMake-generated solution in `build/`. GoodBoy is the default
startup project, with `Source Files` and `Header Files` filters; automatically
built SDL3 targets are grouped in an `SDL3` solution folder, and the ImGui target in a `Dear ImGui` folder. CMake's utility
projects handle build coordination and regeneration and can be left alone.

To build for 32-bit Windows,
use a separate build directory and replace `-A x64` with `-A Win32`.
CMake copies the linked SDL3 DLL beside GoodBoy when linking against
a shared SDL3 target; no separate runtime download is needed for this
build.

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
on `PATH`. Launch `GoodBoy` without arguments to open the desktop frontend.
For installation without administrator privileges, use a per-user prefix:

```sh
cmake --install build --prefix "$HOME/.local"
"$HOME/.local/bin/GoodBoy" -help
```

If needed, add `$HOME/.local/bin` to your shell's `PATH`. You can also set
`-DCMAKE_INSTALL_PREFIX=...` when configuring CMake. For a multi-configuration
build, add `--config Release` to the install command.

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

### Running a game

Launch without arguments to open the desktop frontend. Choose **Open ROM...**
to use the native SDL3 file chooser, or open a ROM directly from a terminal. For example, from the repository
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
battery-backed cartridge data. The worker owns cartridge initialization and teardown. A ROM can be opened,
closed or changed without restarting the application. The desktop application starts from an initialized post-boot state for
the selected model; no separate Nintendo boot ROM is required. The CGB
initialization models cartridge-header-dependent handoff timing and
register state, not the boot animation or user-selected boot palettes.
The model's initial divider and APU phases are preserved instead of
normalizing them to another revision. An alternative boot firmware or
a generic skip-boot initializer may produce a different timing-dependent
test result even when the running hardware model is unchanged.

#### Desktop menus and status

| Menu | Controls |
| --- | --- |
| File | Open ROM (Ctrl+O), recently opened ROMs (current application session), close ROM, exit |
| Emulation | Pause/resume (F5), reset/power cycle (F8), model revision and compatibility override for the next load or reset |
| Link | Listen, connect, disconnect, cancel listen and cancel reconnect |
| View | Resize the window for 2×–6× LCD presentation; the window can also be resized manually |

The LCD remains native 160 × 144 with nearest-neighbor sampling and
integer scaling whenever the available space permits. The status bar reports
the active physical hardware revision, native CGB or compatibility mode,
CPU speed in native CGB, pause/run state and link state. When the local
emulator initiates a serial transfer, it also reports the most recent
request-to-reply latency, including remote processing and socket delivery.
This is **not a pure network RTT**; BGB has no standalone echo/ping packet,
and a passive-only endpoint has no such round-trip measurement.

Changing the model or compatibility menu selection is not a live hardware
mutation: it applies on the next ROM load or reset. Reset uses GoodBoy's
normal save/close/load/start lifecycle, ends any active link and restores
the selected post-boot state. Command-line link settings open on the first
loaded cartridge; subsequent link sessions can be opened from the menu.
The native file picker can be cancelled without closing the current game.
An invalid replacement path is rejected before the existing game is stopped.

Pause is deliberately restricted to an offline session (including no
pending listen/connect/reconnect). This avoids inventing a linked pause
protocol or suspending an in-flight serial byte. Pausing stops guest clocks
and local audio playback; resuming establishes a new host delivery epoch,
without counting the deliberate pause as catch-up debt. Disconnect or
cancel the link first if you need to pause. Neither input bindings nor
persistent configuration formats change.

#### Choosing the hardware model

When no model is specified, GoodBoy reads the cartridge header (byte
`0x0143`). A cartridge advertising CGB support normally starts in native
CGB-C mode; a DMG cartridge starts on DMG-B hardware. The extension
`.gb` or `.gbc` does not determine the model.

Examples:

```sh
./GoodBoy -rom "game.gbc"                     # Automatic model
./GoodBoy -rom "game.gb" -model cgb           # CGB-C, compatibility mode for a DMG ROM
./GoodBoy -rom "game.gbc" -model cgb-e        # Later native CGB revision
./GoodBoy -rom "dual-mode.gbc" -model dmg     # DMG-B, original Game Boy hardware
./GoodBoy -rom "test.gb" -model dmg-0         # Early DMG revision selection
./GoodBoy -rom "test.gb" -model dmg-c         # DMG-C revision selection
./GoodBoy -rom "dual-mode.gbc" -model cgb -compat force
./GoodBoy -rom "dual-mode.gbc" -model cgb -compat dmg
```

For a dual-mode cartridge, `-model dmg` selects genuine DMG emulation
on DMG-B. Use `dmg-0`, `dmg-a`, `dmg-b` or `dmg-c` to select a physical
DMG revision explicitly. The `dmg` alias is identical to `dmg-b`.
DMG-C includes revision-selected OAM overlap and first-pixel BGP timing (14/14 matching AGE tests).
DMG-0 starts with its own CPU, divider, VBlank, logo and APU boot
projection. The DMG timing core remains shared. DMG-C behavior is
constrained by its hardware test references; DMG-A otherwise retains
the established DMG timing path.
The two compatibility overrides retain CGB hardware but disable native
CGB operation. `force` preserves the usual CGB boot identity (`A=0x11`);
`dmg` sets the cartridge-entry accumulator to `0x01` so software that
checks it can select its DMG code path. They do not change the remaining
CGB post-boot state to that of a DMG. Both overrides use the same
automatic title-dependent CGB colorization; choose a physical DMG model
for monochrome output. For ordinary cartridges, leave `-compat auto`
selected.

CGB-only games may fail when forced to run in compatibility mode or on
DMG hardware. A dual-mode game can also choose CGB-specific code based on
the boot identity even if the native hardware features are disabled;
`-compat dmg` is useful when that happens.

Use ROMs you are entitled to use. Games are not included with the emulator.

When applicable, GoodBoy stores battery-backed RAM or MBC7 EEPROM in a `.sav` file and
MBC3/MBC30 or HuC3 clock state in a `.rtc` file alongside the ROM.
The full ROM filename is retained (e.g. `game.gb.rtc` or `game.gbc.rtc`).
All RTCs read and write this filename exclusively and use the shared
GBR v3 format. The original 31-byte clock record holds live/latched
state and the original timestamp/fractional fields. HuC3 additionally
stores its actual RTC alarm registers in the same record; no derived
registers or transient MCU state are saved. The cartridge `.sav` file
remains a raw SRAM or EEPROM dump, with no RTC data appended.
Use separate ROM directories for simultaneous emulator instances
if cartridges save persistent data, to avoid competing writes.

### Controls

| Game Boy input | Keyboard | Gamepad |
| --- | --- | --- |
| D-pad | Arrow keys | D-pad or left analog stick |
| A | A | South face button |
| B | S | East face button |
| Start | Enter | Start |
| Select | Space | Back |

Keyboard and gamepad inputs can be combined.

### Configuration file

GoodBoy uses a single INI-style configuration file for keyboard bindings,
gamepad bindings, rumble, motion axes and custom SDL gamepad mappings.
The older split configuration files are obsolete.

Create the file in the following location:

| Platform | Configuration file |
| --- | --- |
| Windows | `goodboy.ini` beside the executable |
| Linux | `$XDG_CONFIG_HOME/goodboy/goodboy.conf`, or `~/.config/goodboy/goodboy.conf` if unset or empty |
| Other platforms | `goodboy.conf` beside the executable |

GoodBoy creates the Linux configuration directory automatically on startup.
An absolute `XDG_CONFIG_HOME` is respected; relative values are ignored.
The portable layout on other platforms is unchanged. The configuration is
read once before emulation starts; restart GoodBoy after making changes.
Copy [goodboy.conf.example](goodboy.conf.example) to the appropriate
location and filename, or create the file yourself. If no configuration is
available, GoodBoy starts with its built-in defaults.

#### Format

Use the section names `[keyboard]`, `[joypad]` and optionally
`[gamecontrollerdb]`. Section names and action names are case-insensitive.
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
Right. Use SDL input names for the corresponding keys and controller
controls. Controller axes use a `+` or `-` suffix (for example, `leftx+`).
Repeat an action to assign multiple distinct physical controls to it.
Unspecified actions retain their defaults, while explicitly assigning
an action replaces that action's default bindings. Rumble strength is an
integer from 0 to 100 (default 50; 0 disables it). MBC7 stick axes can
also be selected with `MotionX` and `MotionY`; see
[motion controls](#mbc7-motion-controls).

Invalid or conflicting bindings fall back to defaults for their own
section; other valid sections are still usable. An invalid section header
or structurally invalid file is rejected. Missing sections use built-in
defaults. Other section names are reserved for future configuration
features and are currently ignored; command-line options are unchanged.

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
configuration file does not exist. Once `goodboy.ini` or `goodboy.conf`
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

## Architecture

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
window. MBC3/MBC30 and HuC3 reuse the original emulated-time RTC
divider and explicit emulated-clock advancement; only `rtc.cpp` owns the calendar,
offline progression, wall timestamps and RTC file serialization.
HuC3 consumes calendar outputs and submits timestamp writes without
maintaining its own clock. See [ARCHITECTURE.md](ARCHITECTURE.md) and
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
advance guest clocks on their own.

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
| `-model MODEL` | `auto` | Physical hardware: `auto`, `dmg` (alias of `dmg-b`), `dmg-0`, `dmg-a`, `dmg-b`, `dmg-c`, `cgb` (alias of `cgb-c`), `cgb-0`, `cgb-a`, `cgb-b`, `cgb-c`, `cgb-d`, `cgb-e`. |
| `-compat MODE` | `auto` | CGB mode selection: `auto`, `force` (A=11h), `dmg` (A=01h). |
| `-motion MODE` | `auto` | MBC7 input: `auto`, `sensor`, `stick`, `off`. See [motion controls](#mbc7-motion-controls). |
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

| Physical model request | ROM advertises CGB support | ROM does not advertise CGB support |
| --- | --- | --- |
| `-model auto -compat auto` | CGB-C, native | DMG-B |
| `-model dmg -compat auto` | DMG-B (CGB-only games may not run) | DMG-B |
| Explicit DMG revision with `-compat auto` | Selected DMG (CGB-only games may not run) | Selected DMG |
| Explicit CGB model with `-compat auto` | Selected CGB, native | Selected CGB, compatibility |
| `-model auto -compat force` or `dmg` | CGB-C, compatibility | CGB-C, compatibility |
| Explicit CGB model with `-compat force` or `dmg` | Selected CGB, compatibility | Selected CGB, compatibility |

DMG-B and CGB-C are selected by the unqualified `dmg` and `cgb` aliases.
`-compat force` and `-compat dmg` cannot be combined with any explicit
DMG model. The two overrides
differ only in the boot accumulator value, not physical hardware timing.
All native-CGB-only registers remain subject to compatibility-mode
access rules. GoodBoy reports the selected hardware and compatibility
override at startup.

See [Choosing the hardware model](#choosing-the-hardware-model) for
examples. Options are case-sensitive; select the model before loading
the ROM. There is no runtime hardware revision switch while a game is
running.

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
| [src/clock_phase.h](src/clock_phase.h), [src/peripheral_clock.h](src/peripheral_clock.h) | Clock positions, event ordering and DMG peripheral dispatch |
| [src/hardware_model.h](src/hardware_model.h), [src/cgb_clock.h](src/cgb_clock.h), [src/cgb_peripheral_clock.h](src/cgb_peripheral_clock.h), [src/cgb_boot.h](src/cgb_boot.h) | Model selection, CGB CPU/dot domains, speed switching and boot handoff |
| [src/ppu.cpp](src/ppu.cpp) | LCD pipeline, RGB555 output, pixel generation and OAM behavior |
| [src/apu.cpp](src/apu.cpp), [src/apu_clock.h](src/apu_clock.h) | Audio channels, timing, mixing and PCM output |
| [src/memory_bus.cpp](src/memory_bus.cpp), [src/cart.cpp](src/cart.cpp) | Memory map, cached cartridge windows and battery persistence |
| [src/mbc1.h](src/mbc1.h), [src/mbc2.h](src/mbc2.h), [src/mbc3.h](src/mbc3.h), [src/mbc5.h](src/mbc5.h) | Cartridge mapper control and banking (MBC30 shares MBC3) |
| [src/mbc7.cpp](src/mbc7.cpp), [src/mbc7.h](src/mbc7.h) | MBC7 serial EEPROM and accelerometer register device |
| [src/huc1.h](src/huc1.h), [src/huc3.cpp](src/huc3.cpp), [src/huc3.h](src/huc3.h) | Hudson cartridge banking, SRAM/IR selection, HuC3 MCU and alarms |
| [src/cartridge_infrared.cpp](src/cartridge_infrared.cpp), [src/cartridge_infrared.h](src/cartridge_infrared.h) | Shared cartridge optical endpoint, independent of CGB RP |
| [src/host_motion.h](src/host_motion.h) | SDL gamepad sensor selection, unit conversion and analog tilt mapping |
| [src/timer.cpp](src/timer.cpp), [src/dma.cpp](src/dma.cpp) | Guest divider/timer and OAM/VRAM DMA |
| [src/rtc.cpp](src/rtc.cpp), [src/rtc.h](src/rtc.h), [src/rtc_clock.h](src/rtc_clock.h) | Shared cartridge RTC, calendar progression, emulated-time accounting and versioned persistence |
| [src/cgb_infrared.h](src/cgb_infrared.h) | CGB RP optical envelope and lazy timing |
| [src/serial.cpp](src/serial.cpp), [src/link_bgb.cpp](src/link_bgb.cpp) | Guest serial hardware and BGB-compatible network transport |
| [src/host_pacing.h](src/host_pacing.h), [src/host_audio_pacing.h](src/host_audio_pacing.h), [src/host_audio_stretch.h](src/host_audio_stretch.h) | Host frame pacing and adaptive audio |
| [src/emulator_core.cpp](src/emulator_core.cpp), [src/main.cpp](src/main.cpp) | Core integration, input, worker and SDL application lifecycle |
| [src/options.cpp](src/options.cpp), [src/options.h](src/options.h) | Command-line parsing, validation and shared startup configuration |
| [CMakeLists.txt](CMakeLists.txt) | Cross-platform build and automatic SDL3/ImGui dependency resolution |

The optional PPU and APU debug windows and the PPU pixel trace are
compile-time settings in [src/emulator_core.h](src/emulator_core.h):
`CORE_RENDER_PPU_DEBUG`, `CORE_RENDER_APU_DEBUG` and `CORE_PPU_PIXEL_TRACE`.
They are disabled by default; enable the relevant switch and rebuild for
investigation. Keep debugging displays and traces disabled when measuring
normal gameplay performance.

## Accuracy and testing

GoodBoy is developed and regression-tested against hardware-oriented test
ROMs and targeted diagnostic cases, including Blargg, Mooneye, GBMicrotest,
Mealybug, Gambatte's DMG and CGB tests, SameSuite, AGE and RTC3test. Hardware traces,
reference screenshots and DMG netlist investigations help distinguish
hardware behavior from assumptions made by a test or another emulator.

See [TESTING.md](TESTING.md) for suite sources, test procedures, expected
results and hardware-revision caveats. Obtain the test ROMs and their
references separately from the linked upstream projects; GoodBoy does not
bundle ROMs or an automated regression harness. In particular, rebuild
GBMicrotest from source: some of the distributed compiled ROMs are stale or
defective.

### Test suite results

The latest integrated regression replay, completed on **27 December 2026**,
includes MBC30, MBC7, controller mappings and configurable motion axes,
HuC1/HuC3 banking and cartridge infrared, HuC3 MCU/alarm/buzzer behavior,
and the shared RTC implementation based on the original MBC3 RTC.

| Operating mode | Configurations | Unchanged |
| --- | ---: | ---: |
| Physical DMG (0/A/B/C) | 3,697 | 3,697 |
| CGB compatibility mode | 1,548 | 1,548 |
| Native CGB (0/A/B/C/D/E) | 21,277 | 21,277 |
| **Total** | **26,522** | **26,522** |

All configurations retained their recorded guest state, framebuffer,
native PCM and clock fingerprints. The HuC1, HuC3 and subsequent
RTC/MCU/alarm revisions were independently replayed against their
preceding integrated baselines. That RTC integration had **zero
new differential regressions**. A separate 20,000-operation comparison
against the original pre-HuC3 MBC3 RTC also produced an identical
digest, including non-wall-clock persistence fields. The Linux GCC
Release SDL3 desktop build succeeded. The subsequent RTC persistence
correction restores direct clock delivery (no frame cursor) and uses a
single GBR v3 format, with the original GBR v1/v2 readers retained. Its targeted tests passed
14,108 assertions; the complete matrix above was not rerun for that correction.

These are differential stability comparisons, not 26,522 independently
passing hardware oracles. They include repeated ROM/model combinations,
known discrepancies and bounded or manually scored tests. The raw
hardware-reference tables below retain the results established on
26 December 2026 after the CGB DIV-write square-clock, normal-speed
CH1 retrigger and NR10 sweep-overflow corrections. The new selection
is not identical to the earlier 36,845-comparison matrix.

See [latest integrated regression](TESTING.md#latest-integrated-regression)
for the suite breakdown and methodology. Earlier firmware, DMA, RTC,
host/link and infrared verification is recorded separately.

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

#### DMG-CPU B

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

#### Game Boy Color

| Suite / reference | CGB-0 | CGB-A | CGB-B | CGB-C (default) | CGB-D | CGB-E |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Gambatte single-value numeric (raw CGB-04C) | 2,552/2,555 | 2,555/2,555 | 2,555/2,555 | 2,555/2,555 | 2,548/2,555 | 2,539/2,555 |
| Gambatte additional LCD-numeric (raw CGB-04C) | 451/465 | 455/465 | 455/465 | 465/465 | 465/465 | 439/465 |
| Gambatte combined numeric (raw CGB-04C) | 3,003/3,020 | 3,010/3,020 | 3,010/3,020 | 3,020/3,020 | 3,013/3,020 | 2,978/3,020 |
| OAM DMA LCD-numeric subset (raw CGB-04C) | 377/387 | 377/387 | 377/387 | 387/387 | 387/387 | 361/387 |
| Gambatte native RGB images (raw CGB-04C) | 195/198 | 195/198 | 195/198 | 195/198 | 170/198 | 170/198 |
| Mooneye (CGB-compatible selection) | 86/86 | 86/86 | 86/86 | 86/86 | 86/86 | 86/86 |
| AGE register (B/C/E oracles) | — | — | 27/27 | 27/27 | — | 27/27 |
| AGE caution speed-switch tests | — | — | 1/1 | 1/1 | — | 1/1 |
| AGE images (native RGB / normalized compatibility shades) | — | — | 7/7 | 7/7 | — | 7/7 |
| Mealybug (model-labelled exact RGB references) | — | — | — | 27/27 | 20/20 | — |
| Mealybug vs. SameBoy 1.0.2 (shade comparison) | — | — | — | 21/31 | 21/31 | 21/31 |
| cgb-acid2 (exact RGB image) | Pass | Pass | Pass | Pass | Pass | Pass |
| cgb-acid-hell (shared RGB reference) | Pass | Pass | Pass | Pass | 22864/23040 px | Pass |
| dmg-acid2 (CGB compatibility, exact RGB) | Pass | Pass | Pass | Pass | Pass | Pass |
| Gambatte audio activity (raw CGB-04C) | 86/95 | 95/95 | 95/95 | 95/95 | 74/95 | 74/95 |
| Gambatte speed-switch audio subset (overlaps above) | 36/36 | 36/36 | 36/36 | 36/36 | 18/36 | 18/36 |
| Blargg CGB sound singles | 11/12 | 11/12 | 11/12 | 12/12 | 12/12 | 12/12 |
| SameSuite APU (raw 70-ROM comparison) | 46/70 | 63/70 | 46/70 | 42/70 | 63/70 | 63/70 |
| SameSuite APU (explicit revision suffix filter) | 46/67 | 59/63 | 46/67 | 42/63 | 63/63 | 63/63 |

A dash means no model-labelled comparison was scored, not a pass.
The raw CGB-04C Gambatte expectations are comparison oracles for the
CGB-C revision and its startup conditions. A mismatch on another
revision may reflect different hardware or the original boot firmware's
handoff rather than an emulation defect. The tables deliberately retain
raw scores, including explained cross-revision differences.
A raw mismatch is not automatically an emulation failure: interpret
the reference's hardware revision, firmware and initialized state.
Known revision-dependent outcomes are retained, and unresolved ones
remain measurement targets rather than being silently counted as passes.
The additional 465 LCD-numeric cases are disjoint from the 2,555
single-value tests. The OAM DMA row is a subset of the 465, and the
speed-switch audio row is a subset of the 95 audio tests.

**CGB-C passes all 3,020 numeric cases and all 95 audio-activity cases.**
Across the six revisions, 15,304/15,330 single-value and 18,034/18,120
combined numeric comparisons match the raw expectations. All six
models pass their selected 86 Mooneye ROMs. All available model-labelled
AGE register, caution and image tests and Mealybug shade references
pass; cgb-acid2 and compatibility-mode dmg-acid2 pass on every CGB
model. The colorization revision also matches all 62 exact RGB
compatibility images (47 Mealybug, 9 AGE and 6 dmg-acid2) without
changing the prior shade-based timing scores.

The remaining raw differences are best interpreted by hardware revision:

- **CGB-0:** the original launch firmware takes an additional 524 T-cycles
  relative to the standard firmware for the relevant test headers.
  Three DIV/TIMA, four LCD-numeric APU and nine audio-activity
  discrepancies (16 comparisons in total) are reproduced by executing
  that original firmware in Gambatte and SameBoy. Switching back to
  the original standard CGB firmware in the same Gambatte core
  restores all 13 CGB-C APU expectations, isolating the boot precondition
  rather than a runtime APU defect. GoodBoy already reproduces all 13.
  The raw 3,003/3,020 numeric and 86/95 audio scores remain visible;
  seven numeric differences and all nine audio differences have
  firmware-execution explanations. The ten other numeric differences
  are revision-dependent OAM DMA contention, described below. See
  [CGB-0 initial APU timing and original firmware](TESTING.md#cgb-0-initial-apu-timing-and-original-firmware).
- **CGB-0/A/B:** all 30 OAM DMA LCD-numeric differences (ten ROMs per
  model) exactly match SameBoy 1.0.2 with the corresponding model and
  original boot firmware. GoodBoy CGB-0/A use CPU-write data at the
  DMA destination; B resolves the two bytes with bitwise AND; C/D/E
  retain the DMA data. Gambatte produces the CGB-C results with both
  original CGB-0 and standard CGB firmware, isolating the runtime
  arbitration model, not a startup effect. The follow-up also agrees
  in 360/360 phase-probe comparisons and all 16 exhaustive paired
  signatures (2,097,152 transfers across GoodBoy and SameBoy).
  [which.gb v0.4](https://github.com/mattcurrie/which.gb) corroborates the
  A/B hardware distinction; it does not prove the full AND truth table
  or the CGB-0 extension. These are revision-dependent reference
  differences, not identified GoodBoy defects. The raw 377/387 DMA
  scores remain unchanged; physical early-revision validation remains
  desirable. See [WRAM DMA contention](TESTING.md#cgb-0ab-wram-dma-contention-and-cgb-e-auxiliary-oam).
- **CGB-D/E:** five/six LCD/LY/STAT differences and two OAM read-boundary
  differences per model remain against CGB-C. Matching-model AGE tests
  constrain the retained read apertures; forcing the CGB-C behavior
  breaks CGB-E tests. SameBoy reproduces the four OAM read differences.
  CGB-E also has eight speed-switch TIMA differences; its narrower
  capture aperture is required by the CGB-E AGE timer test.
- **CGB-E:** 26 additional LCD-numeric OAM DMA cases use revision-specific
  auxiliary OAM behavior. Their exact outputs agree with previously
  verified SameBoy CGB-E results, not new hardware captures.
- **APU:** CGB-D/E each retain 21 CH1 audio-activity differences against
  CGB-C. However, the revised square-clock and sweep paths resolve
  all six previously failing generic SameSuite tests on D/E, yielding
  63/63 on each after the explicit revision-suffix filter. Across
  all six models the raw SameSuite score improves from 296/420 in
  the post-contention documentation snapshot to 308/420 after the
  D/E correction and **323/420** after sharing the clock/sweep
  corrections (+27 cumulative; +15 in the final step).
  Early-model CGB-0/B/C still read 143/144 matching bytes in
  `channel_1_sweep_restart`; disabling their revision-specific PCM
  mask would pass this generic test but break the explicitly labelled
  `channel_1_freq_change_timing-cgb0BC`. The latter retains 16/16
  matching bytes on each applicable model. The Blargg early-chip
  trigger and other generic SameSuite discrepancies likewise require
  revision-aware interpretation. See [CGB audio](TESTING.md#cgb-audio).

**Native CGB images:** three ROMs differ by eight pixels each because
they leave OBJ palette 0 color 2 unwritten. Experiments with original
CGB-0, CGB and CGB-E firmware in SameBoy show that the boot programs
leave that entry untouched in native mode. Setting the initial value
to RGB555 0x4261 reproduces the references, but no universal physical
power-up pattern has been established. CGB-D/E have another 25
differences each against the shared CGB-C image references. The
CGB-D cgb-acid-hell result differs by 176 pixels from the shared image;
the earlier model-specific SameBoy CGB-D comparison matched exactly.

Of the 86 combined numeric reference differences, seven are explained
by the original CGB-0 firmware, 60 have matching-model emulator
reproductions (30 early WRAM DMA, 26 auxiliary OAM and four late OAM
read cases), and 19 late LCD/STAT and TIMA results are constrained by
revision-labelled tests and counterfactuals. This classifies the
evidence for the differences; it is not an adjusted pass count or
proof that every detail matches physical silicon. The nine CGB-0 audio
activity differences are separate from that numeric total. Image,
audio and other suite differences are discussed independently.

See [TESTING.md](TESTING.md#remaining-cgb-follow-up) for the individual
numeric cases, the revision-aware evidence, counterfactual tests and
remaining measurement priorities. The raw outcomes are not silently
converted into passes. In particular, the aggregate raw numeric score
is not a physical hardware-accuracy percentage.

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
- Infrared: 3,396/3,420 observations agree with SameBoy 1.0.2, including
  all 3,072 RP register-mask samples. The 24 intentional differences
  arise from GoodBoy allowing the receiver to fade under prolonged
  illumination. 60,000 randomized lazy/scalar comparisons and eight
  edge/long-gap checks passed. These are deterministic model checks,
  not optical measurements on each physical CGB revision.

See [TESTING.md](TESTING.md) for pinned inputs, completion conditions,
known discrepancies, integration checks and the distinction between
oracle scoring and differential regression. No suites are bundled with
the emulator, and different suites must not be added into one overall
accuracy percentage.

## Project

GoodBoy development builds on the original
[GoodBoy repository](https://github.com/TheDrudgerist/GoodBoy) and its
[oppernerd fork](https://github.com/oppernerd/GoodBoy). This README describes
the extended, clock-phase-based fork with DMG and Game Boy Color
emulation, host pacing and serial link implementation.
