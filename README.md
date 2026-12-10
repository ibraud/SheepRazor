![SheepRazor text logo, open source, preserving software history subtitle, and a surprised shorn sheep next to a straight razor](SHEEPRAZOR.jpg)

# SheepRazor

A fork of SheepShaver with modern performance improvements including an ARM JIT compiler, GPU-accelerated RAVE and OpenGL graphics, and an experimental seamless/rootless mode with multi-monitor support.

Status: early. Seamless mode is not fully implemented yet. See [PLAN.md](PLAN.md).

macOS on Apple silicon is the main host; Windows 11 and Haiku come later.
The guest is Mac OS 9.0.4.

## Download

Ready-to-run builds are on the
[Releases](https://github.com/ibraud/SheepRazor/releases) page. The macOS
build is for Apple silicon and is signed and notarized. Its zip also holds
the RAVE and OpenGL extensions for the guest. You still need your own ROM
and Mac OS 9.0.4 (see [Requirements](#requirements)). To build from source,
see [Build](#build).

## Origin

Forked from [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu),
itself a fork of [cebix/macemu](https://github.com/cebix/macemu), the home of
Basilisk II and SheepShaver by Christian Bauer and Marc Hellwig. The whole
macemu tree is kept, with history, because SheepShaver shares sources with
Basilisk II. The upstream README is in [README.upstream.md](README.upstream.md).

Code and ideas from other projects:

- **macemu-jit** by Rui Carmo ([rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit)):
  the AArch64 JIT for the PowerPC CPU, imported from commit `ba4a541f` and
  changed here.
- **SheepStation** by Ken Hawkins ([khawkins98/sheepstation](https://github.com/khawkins98/sheepstation)):
  the macOS W^X handling for JIT code (`jit-target-cache.hpp`, from commit
  `70b399bb`, unchanged). SheepStation was also read as a reference for the
  JIT's code invalidation and for NewWorld ROM support. No other
  SheepStation code is in this tree.
- **zydeco's rootless mode** for Basilisk II: the idea behind the first,
  single-window stage of seamless mode. No code was taken.

[COPYRIGHT](COPYRIGHT) lists the copyright holders and the upstream files
changed in this fork.

## What this fork changes

Seamless mode
- Every guest window becomes a borderless host window, with the guest's own
  title bar and controls, stacked among the windows of other applications.
- The guest menu bar replaces the host's while SheepRazor is in front.
- Raises in the guest and on the host are kept in step.
- Clicks outside guest windows go to the host.
- Ctrl-F2 shows the whole guest screen, desktop included, in a full-screen
  Space, and hides it again.
- Up to four guest displays in seamless mode (in progress: the guest has
  them, but only the first is shown on the host so far).

3D for the guest
- A RAVE (QuickDraw 3D Accelerator) drawing engine provided by the
  emulator. It draws on the host GPU through SDL's GPU API (Metal,
  Direct3D 12, Vulkan), or on the CPU. Its shaders come from one HLSL
  source.
- ATI's RAVE extensions, which Deus Ex uses.
- An OpenGL library for the guest. It stands in for Mac OS 9's
  OpenGLLibrary and draws through the RAVE engine's GPU code. Quake III
  Arena runs on it.
- OpenGL follows the gamma ramp programs set, as the video card did.

CPU
- The AArch64 JIT from macemu-jit, off unless `jit` is on. Changes here:
  - It works within the W^X rules of macOS.
  - When guest code changes, only the compiled blocks over that code are
    dropped.
  - A guest store over compiled code drops that code.
  - Fixes to condition-register and branch handling.
- The PowerPC interpreter links cached blocks to the blocks that follow
  them.
- Interrupt flags are updated atomically on hosts without a spinlock.
- The guest time base counts from the emulator's start.

Input and display
- The mouse is grabbed for programs that read it through InputSprocket.
- ADB fixes.
- SDL3 on macOS.
- 120 Hz presentation on displays that refresh that fast.
- Display changes are handled while the guest runs.
- Workaround for the Finder's drag highlight on screens wider than 2048
  pixels.

Shared folders (ExtFS)
- The volume is named after the shared folder, or set with `extfsname`.
- The volume's modification date follows changes made on the host.

Testing
- `testctl`: a loopback control channel for scripted tests (mouse, keys,
  screenshots, registers, frame rates).
- Host-side scenario tests, and tools that read the guest's window list.

## Requirements

- A PowerPC Macintosh ROM and a copy of Mac OS (target: 9.0.4). Neither is
  included, and neither may be added to this repository.
- SDL3, GMP and MPFR.

## Build

### macOS (arm64)

Needs Xcode, and SDL3, GMP and MPFR from Homebrew (`brew install sdl3 gmp mpfr`).
The Xcode project expects Homebrew under `/opt/homebrew`.

```
cd SheepRazor/src/MacOSX
xcodebuild build -project SheepShaver_Xcode8.xcodeproj -scheme SheepShaver \
    -configuration Release ARCHS=arm64 ONLY_ACTIVE_ARCH=YES
```

The result is `SheepRazor.app`. The `SheepRazor/` folder is upstream's
`SheepShaver/` under a new name; upstream's documents, such as
[README.upstream.md](README.upstream.md), still use the old one. The Xcode
project and scheme, `.sheepvm` bundles and the prefs file keep their
SheepShaver names, so existing VMs work unchanged.

The Unix makefile builds `SheepRazor`. Other hosts are as in
[README.upstream.md](README.upstream.md). The Windows build still produces
`SheepShaver.exe` and has not been checked on this fork lately.

## Settings

In the prefs file:

| Setting | Effect |
|---|---|
| `screen seamless` | Seamless mode: one host window per guest window |
| `screen seamless/overlay` | The earlier stage: one transparent window carries all guest windows |
| `displays N` | Guest displays in seamless mode, 1 to 4 (only the first is shown on the host so far) |
| `rave true` | Offer the guest the RAVE engine (`ravegpu false` draws on the CPU) |
| `opengl true` | Offer the guest OpenGL (`glgamma false` ignores the gamma ramp) |
| `jit true` | The AArch64 JIT, on arm64 hosts |
| `extfsname NAME` | Name of the shared-folder volume |
| `testctl PORT` | The test control channel on 127.0.0.1; off by default |

RAVE and OpenGL each need a file in the guest's Extensions folder:
`tools/rave/mkplugin.py` makes "SheepRazor RAVE" and `tools/gl/mkgllib.py`
makes "SheepRazor OpenGL". The OpenGL library replaces Apple's
OpenGLLibrary, which must be taken out. Both refuse to load without the
emulator.

## Seamless mode

Set `screen seamless` in the prefs file (macOS for now, Mac OS 9.0.4 guest).
The guest screen takes the size of the main display and its desktop is not
drawn. Every guest window becomes a borderless host window of its own, with
the guest's own title bar and controls, and sits among the windows of other
applications. The guest menu bar replaces the host's while the emulator is
the active application. Clicks elsewhere go to the host. Quit with the
guest's Special > Shut Down.

The guest desktop and its icons are hidden. Ctrl-F2 (the emulator's hotkey
modifier plus F2) shows the whole guest screen, desktop included, in a
full-screen Space of its own (macOS), and Ctrl-F2 again goes back.

`screen seamless/overlay` is the simpler earlier stage: one transparent
host window carries all guest windows. See [PLAN.md](PLAN.md) for what
works and what does not yet.

Tests: `tests/seamless/run.sh`. `tools/guestwin/guestwin.py` prints the
guest's window tree from a running emulator.

## Scripted testing

Setting `testctl <port>` in the prefs file opens a control channel on
127.0.0.1 for test scripts: mouse, keys and screenshots of the guest screen.
It is off by default. Commands are listed at the top of
`SheepRazor/src/seamless/testctl.cpp`.

## License and trademarks

GNU General Public License, version 2 or later, as for upstream. See
[LICENSE](LICENSE) and [COPYRIGHT](COPYRIGHT).

SheepRazor™ and the SheepRazor logo are trademarks of Isaac Braud. The GPL
covers the code, not the name: if you distribute a modified version,
please give it another name. This is a request, not an added condition on
the GPL.

SheepShaver is the name of the original emulator by Christian Bauer and
Marc Hellwig, used here only to say where this fork comes from.
SheepStation and its logo are trademarks of Ken Hawkins. Apple, Mac,
Mac OS, Macintosh and QuickDraw are trademarks of Apple Inc. OpenGL is a
trademark of Hewlett Packard Enterprise, used by permission by Khronos.
ATI and Rage are trademarks of Advanced Micro Devices, Inc. Other names
belong to their owners.

SheepRazor is not affiliated with or endorsed by Apple, the SheepShaver
authors, the macemu or macemu-jit maintainers, or SheepStation.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).
