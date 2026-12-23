![SheepRazor text logo, open source, preserving software history subtitle, and a surprised shorn sheep next to a straight razor](SHEEPRAZOR.jpg)

# SheepRazor

A fork of SheepShaver with modern performance improvements including an ARM JIT compiler, GPU-accelerated RAVE and OpenGL graphics, and an experimental seamless/rootless mode with multi-monitor support.

Status: early. Seamless mode is not fully implemented yet. [PLAN.md](PLAN.md) has what is done, the open faults and what is planned.

macOS on Apple silicon is the main host. Releases from 0.2.0 also have a
macOS build for Intel Macs and a Windows 11 build for x64, both tested less;
Haiku comes later.
Linux on AArch64 builds and boots the guest in a window, on X11 or
Wayland, with or without the JIT, with sound, networking, and RAVE and
OpenGL on the GPU (tried on a Raspberry Pi 5, under Xvfb, in a headless
Wayland compositor and with no display; a physical display is untried).
Linux on x86-64 builds and boots the guest with or without the dyngen
JIT (tried with no display on Arch Linux and on Ubuntu under WSL2).
The guest is Mac OS 9.0.4.

![Mac OS 9 Finder windows and the guest menu bar among macOS windows and the Dock](docs/screenshots/seamless-mode.jpg)

*Seamless mode: the guest's Finder windows sit among the host's windows,
under the guest's menu bar.*

![The Quake III Arena demo running in a SheepRazor window](docs/screenshots/quake3-opengl.jpg)

*The Quake III Arena demo in window mode, drawn on the host GPU through
SheepRazor's OpenGL library, with the JIT on.*

## Download

Ready-to-run builds are on the
[Releases](https://github.com/ibraud/SheepRazor/releases) page. The macOS
build is universal (Apple silicon and Intel) and is signed and notarized;
the Windows build is for 64-bit Windows 11. Each zip also holds the RAVE and
OpenGL extensions for the guest. You still need your own ROM
and Mac OS 9.0.4 (see [Requirements](#requirements)). To build from source,
see [Build](#build). Either way, continue with
[Getting started](#getting-started).

## Getting started

The release zip holds:

- `SheepRazor.app` (macOS) or `SheepRazor.exe` with its DLLs (Windows x64);
- `Guest Extensions`: `SheepRazor RAVE.bin` and `SheepRazor OpenGL.bin`,
  in MacBinary format, for the guest's Extensions folder;
- this README, COPYRIGHT and SDL3's licence. SDL3 is bundled with the
  app.

The steps below are for macOS; the Windows differences are under
[Start the VM](#3-start-the-vm). The `jit true` line turns on the AArch64
JIT on an Apple silicon Mac; the Intel and Windows builds have their own
JIT, which is the same setting.

### 1. The VM folder

A VM is a folder named `NAME.sheepvm`. It holds the ROM, the disk image and
a text file named `prefs`. A starting `prefs` file:

```
rom /path/to/NAME.sheepvm/ROM
disk /path/to/NAME.sheepvm/disk.hfv
ramsize 268435456
screen seamless
jit true
rave true
opengl true
```

- `ramsize` is in bytes: 256 MB here.
- `screen seamless` shows each guest window as its own window on the Mac.
  Ctrl-F2 shows the whole guest screen and switches back.
- `jit true` turns on the arm64 JIT, which is off by default.
- `rave true` and `opengl true` offer the guest 3D drawing. Each needs its
  extension in the guest (step 4).

[Settings](#settings) lists the other options.

### 2. The disk image

The guest's hard disk is one file. Make it Mac OS Standard (HFS), not Mac
OS Extended (HFS+): the hfsutils commands below, which copy files onto the
disk from the Mac, cannot write HFS+. Install them with
`brew install hfsutils`.

A blank 1 GB disk:

```
cd /path/to/NAME.sheepvm
mkfile -n 1g disk.hfv
```

`mkfile -n` makes a sparse file: it takes space on the Mac only as the
guest writes to it.

To install Mac OS 9.0.4, add the CD image to `prefs` and boot from it:

```
cdrom /path/to/MacOS-9.0.4-CD.iso
bootdriver -62
```

While you install, `screen win/1024/768` in place of `screen seamless`
shows the whole guest screen in one window. When the guest offers to
initialize the blank disk, accept, choosing Mac OS Standard if it asks.
Install onto it, then remove the `bootdriver` line and put
`screen seamless` back.

hfsutils can also format the disk on the Mac:
`hformat -l "Macintosh HD" disk.hfv`. Mac OS 8.6 installs onto such a
disk; installing 9.0.4 onto one has not been tried yet.

If you already have a disk image with Mac OS 9.0.4 installed, put it in the
folder instead. Step 4 needs it to be HFS too.

### 3. Start the VM

```
open -a /path/to/SheepRazor.app --args /path/to/NAME.sheepvm
```

On Windows 11 (x64) there is no `.sheepvm` folder: `SheepRazor.exe` reads
the file `SheepShaver_prefs` in the folder it is started from, or the file
named by `--config PATH`. It takes the same settings as above, with
Windows paths in `rom` and `disk`. Make the disk image on a Mac, or with
any tool that makes a blank file, and format it HFS in the guest as in
step 2; copying the 3D extensions in (step 4) needs hfsutils, which has not
been tried on Windows.

### 4. The 3D extensions

1. Shut the guest down with Special > Shut Down, so that SheepRazor quits
   and closes the disk image. Never use hfsutils on an image SheepRazor has
   open.
2. Keep a copy of the image: `cp -c disk.hfv disk-backup.hfv`.
3. From the folder that holds `Guest Extensions`:

   ```
   hmount /path/to/NAME.sheepvm/disk.hfv
   hrename ":System Folder:Extensions:OpenGLLibrary" ":OpenGLLibrary (Apple)"
   hcopy -m "Guest Extensions/SheepRazor RAVE.bin" ":System Folder:Extensions:"
   hcopy -m "Guest Extensions/SheepRazor OpenGL.bin" ":System Folder:Extensions:"
   humount
   ```

   Our OpenGL library replaces Apple's OpenGLLibrary, so the `hrename` line
   moves Apple's out of the Extensions folder. Leave that line out if the
   file is not there. Mac OS 8.6 has no OpenGL of its own, and our library
   works there alone. Apple's OpenGL 1.0, from the 8.6 CD's Macintosh SW
   folder, also installs; move its OpenGLLibrary out in the same way.
   Programs that also need Apple's OpenGLMemory, such as the Quake III
   demo, need OpenGL 1.0 installed for it. Its OpenGLUtility (GLU) works
   with our library, as 9.0.4's does.
4. Start the VM again. In the Monitors control panel, choose Thousands or
   Millions of colours: RAVE and OpenGL need them.

[AGENTS.md](AGENTS.md#guest-setup) has more on setting up the guest,
including sound and a shared folder with the Mac.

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
  JIT's code invalidation and for NewWorld ROM support: the NewWorld
  pseudo-kernel follows the design of its PseudoKernel, written anew here.
  No other SheepStation code is in this tree.
- **PocketShaver** by Sierra Burkhart ([sierra760/PocketShaver](https://github.com/sierra760/PocketShaver)):
  the fix for AltiVec merges, packs and unpacks (the pixel forms
  included) whose destination is also a source (commit `dee0bc7b`),
  extended here to vperm, vsldoi and vsro; the sound output's own
  answer to the siCompressionFactor query (commit `89e89321`), here
  written from the Sound Manager's public documentation; and the video
  driver's status calls clearing the flag and reserved fields they
  return (commit `0c30b2f4`), the idea only, written here.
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
- A full-screen game gets that Space on its own while it runs.
- Up to four guest displays in seamless mode, one per host display (macOS;
  the guest's main display is the host's primary one; not yet checked by
  hand).

3D for the guest
- A RAVE (QuickDraw 3D Accelerator) drawing engine provided by the
  emulator. It draws on the host GPU through SDL's GPU API (Metal,
  Direct3D 12, Vulkan), or on the CPU. Its shaders come from one HLSL
  source.
- ATI's RAVE extensions, which Deus Ex uses.
- An OpenGL library for the guest. It stands in for Mac OS 9's
  OpenGLLibrary and draws through the RAVE engine's GPU code. Quake III
  Arena runs on it.
- The screen follows the gamma ramp programs set, as the video card did:
  DrawSprocket's fades and a game's brighter ramp show, in window and
  seamless mode.

CPU
- The AArch64 JIT from macemu-jit, off unless `jit` is on. Changes here:
  - It works within the W^X rules of macOS.
  - It is built in on Linux on AArch64 too.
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
  In seamless mode the grab hotkey, Ctrl-F5, grabs only for such a
  program and otherwise only lets go: there the host cursor is the
  guest's, and a grab would hide it.
- In window mode the host draws the guest's pointer, so it moves at the
  host's rate. Program cursors go to the host when it can show them
  exactly, colour ones included; others, such as the I-beam, QuickDraw
  draws.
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

The result is `SheepRazor.app`. The guest extensions come from
`python3 tools/rave/mkplugin.py` and `python3 tools/gl/mkgllib.py`, which
write `SheepRazor RAVE.bin` and `SheepRazor OpenGL.bin` into the current
folder. For [Getting started](#getting-started), put them in a folder named
`Guest Extensions`.

The `SheepRazor/` folder is upstream's
`SheepShaver/` under a new name; upstream's documents, such as
[README.upstream.md](README.upstream.md), still use the old one. The Xcode
project and scheme, `.sheepvm` bundles and the prefs file keep their
SheepShaver names, so existing VMs work unchanged.

The Unix makefile builds `SheepRazor`; for Linux, see
[AGENTS.md](AGENTS.md#linux). Other hosts are as in
[README.upstream.md](README.upstream.md). The Windows build produces
`SheepRazor.exe`; seamless mode runs on Windows 11, with less tested
there than on macOS (PLAN.md, "Host platforms").

## Settings

In the prefs file:

| Setting | Effect |
|---|---|
| `screen seamless` | Seamless mode: one host window per guest window |
| `screen seamless/overlay` | The earlier stage: one transparent window carries all guest windows |
| `screen win/W/H` | The whole guest screen in one window, W by H |
| `frameskip N` | Look for changes in the guest's screen every Nth refresh: 60 a second in window mode, 120 in seamless mode on a display of 100 Hz or more. The default is 1 here; upstream's is 8 (7.5 a second in window mode) |
| `hardcursor false` | In window mode, QuickDraw draws every pointer into the frame, as upstream does. The default, `true`, lets the host draw each pointer it can show exactly. Ctrl-F5 does not grab the mouse while the host draws the pointer |
| `displays N` | Guest displays in seamless mode, 1 to 4; without it, one per host display at startup (macOS) |
| `autodesktop false` | In seamless mode, full-screen programs stay among the host's windows instead of switching to desktop mode |
| `seamlessmodes false` | In seamless mode, offer only the display's size, not the standard smaller ones (640x480 to 1600x1200) shown scaled to fit (macOS; not yet on Windows) |
| `rightclick false` | A host right-click goes to the guest as a second mouse button, which Mac OS 9 ignores, instead of Control-click; no contextual menu (default on; window and seamless modes) |
| `ignoreillegal true` | Step over an illegal instruction in the guest, as upstream does. By default the emulator says where it is and stops: none is known in a working guest |
| `windowsizes false` | In window mode, offer the guest only the window's size and the smaller standard ones. By default the standard sizes that fit on the host display (640x480 to 1600x1200) and the display's own size are offered too, held back until the guest has picked its start-up mode, so that it starts at `screen win/W/H`; the guest picks one in its Monitors panel and the window takes that size (not yet on Windows) |
| `rave true` | Offer the guest the RAVE engine (`ravegpu false` draws on the CPU) |
| `opengl true` | Offer the guest OpenGL |
| `gamma false` | Show the screen as the guest wrote it, whatever gamma ramp it sets: no fades. By default the screen, the pointer and seamless mode's windows go through what a ramp changes from the one Mac OS sets when it starts. With it off, OpenGL's pictures alone go through the ramp, and `glgamma false` turns that off too |
| `gamepad true` | Trial: offer the host's game controllers to InputSprocket games |
| `jit true` | The AArch64 JIT on arm64 hosts; the dyngen JIT on x86 hosts (Windows, Linux on x86-64) |
| `extfsname NAME` | Name of the shared-folder volume |
| `testctl PORT` | The test control channel on 127.0.0.1; off by default |

RAVE and OpenGL each need a file in the guest's Extensions folder:
`tools/rave/mkplugin.py` makes "SheepRazor RAVE" and `tools/gl/mkgllib.py`
makes "SheepRazor OpenGL". The OpenGL library replaces Apple's
OpenGLLibrary, which must be taken out. Both refuse to load without the
emulator.

Game controllers need "SheepRazor Gamepad" in Extensions too, from
`tools/gamepad/mkdriver.py`. It is an InputSprocket driver and sits beside
Apple's InputSprocket Extension. Make it at the commit the app was built
from: the emulator refuses a driver whose layout differs from its own.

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
A program that hides the guest's menu bar, as full-screen games do, gets
the same desktop mode on its own, and the program's end takes it away
again. Turned on or off by hand meanwhile, desktop mode is left as the
user set it. `autodesktop false` turns this off. On a display with a
camera housing, whose full-screen Space starts below the housing, Ctrl-F2
switches the guest to the Space's size, so that its menu bar shows below
the housing, and back to the display's size on the way out. In seamless
mode the guest screen reaches the display's bottom edge, and part of its
menu bar is behind the housing. Desktop mode for a full-screen program
leaves the program's resolution alone and shows it scaled to fit.

Besides the display's own size, the main display offers the standard
sizes smaller than it: 640x480, 800x600, 1024x768, 1152x870, 1280x1024
and 1600x1200. A game or the Monitors control panel can pick one. The
guest screen is then shown in desktop mode, scaled to fit the display with
its proportions kept (black bands at the sides or top and bottom;
`scale_integer true` scales by whole steps only), and the pointer is kept
to it. Ctrl-F2 does nothing meanwhile, except after the program's
full-screen Space was left from the host side, where it goes back there.
Back at the display's size, seamless
mode is as before. At start-up the guest always takes the display's size.
`seamlessmodes false` offers the display's size only.

`screen seamless/overlay` is the simpler earlier stage: one transparent
host window carries all guest windows. [PLAN.md](PLAN.md) lists what is
done and the open faults.

Tests: `tests/seamless/run.sh`. `tools/guestwin/guestwin.py` prints the
guest's window tree from a running emulator.

## Scripted testing

Setting `testctl <port>` in the prefs file opens a control channel on
127.0.0.1 for test scripts: mouse, keys and screenshots of the guest screen.
It is off by default. Commands are listed at the top of
`SheepRazor/src/seamless/testctl_commands.cpp`.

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
