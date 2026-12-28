![SheepRazor text logo, open source, preserving software history subtitle, and a surprised shorn sheep next to a straight razor](SHEEPRAZOR.jpg)

# SheepRazor

A fork of SheepShaver with modern performance improvements including an ARM JIT compiler, GPU-accelerated RAVE and OpenGL graphics, and an experimental seamless/rootless mode with multi-monitor support.

Status: early. Seamless mode is not fully implemented yet. [PLAN.md](PLAN.md) has what is done, the open faults and what is planned.

macOS on Apple silicon is the main host. The releases also have builds
for Intel Macs, for Windows (64-bit and 32-bit) and for Linux (arm64 and
x86-64), all tested less; Haiku comes later.
Linux on AArch64 builds and boots the guest in a window, on X11 or
Wayland, with or without the JIT, with sound, networking, and RAVE and
OpenGL on the GPU (tried on a Raspberry Pi 5, under Xvfb, in a headless
Wayland compositor and with no display; a physical display is untried).
Linux on x86-64 builds and boots the guest with or without the dyngen
JIT (tried with no display on Arch Linux and on Ubuntu under WSL2).

The guest is Mac OS 9.0.4, or Mac OS 9.1 to 9.2.2. Most of the testing
was done with 9.0.4. The later systems start from their own, later ROM
file and play sound; [Mac OS 9.1 to 9.2.2](#mac-os-91-to-922) says what
has been tried on them.

![Mac OS 9 Finder windows and the guest menu bar among macOS windows and the Dock](docs/screenshots/seamless-mode.jpg)

*Seamless mode: the guest's Finder windows sit among the host's windows,
under the guest's menu bar.*

![The Quake III Arena demo running in a SheepRazor window](docs/screenshots/quake3-opengl.jpg)

*The Quake III Arena demo in window mode, drawn on the host GPU through
SheepRazor's OpenGL library, with the JIT on.*

## Download

Ready-to-run builds are on the
[Releases](https://github.com/ibraud/SheepRazor/releases) page. All are
pre-releases.

| Host | Download | Needs |
|---|---|---|
| macOS 12 or later, Apple silicon and Intel | 0.3.0, `macOS-universal.zip`: the app, signed and notarized | Nothing more. Tried on macOS 27 only, and its Intel half only under Rosetta 2. 0.3.1 has no macOS file, because nothing in it changes the macOS app |
| Windows, 64-bit | 0.3.1, `Windows-x64.zip` | Nothing more: SDL3 and the compiler's runtime DLLs are in the zip. Run on Windows 11 only |
| Windows, 32-bit | 0.3.1, `Windows-x86.zip` | The same. It also runs on 64-bit Windows |
| Linux, arm64 | 0.3.1, `Linux-arm64.tar.gz` | SDL 3 (`libSDL3.so.0`; on Debian 13, `apt install libsdl3-0`), glibc 2.38 or later |
| Linux, x86-64 | 0.3.1, `Linux-x64.tar.gz` | SDL 3 (on Arch Linux, `pacman -S sdl3`), glibc 2.43 or later. Debian 13 and Ubuntu 24.04 have an older glibc: [build it](AGENTS.md#linux) there |

Each download also holds the RAVE and OpenGL extensions for the guest;
the Windows and Linux ones add a note on what was tested with those very
files. The release notes give each file's SHA-256 and the known faults.

You still need your own ROM file and Mac OS (see
[What you need](#what-you-need)). To build from source, see
[Build](#build). Either way, continue with
[Getting started](#getting-started).

## Getting started

The download holds:

- the emulator: `SheepRazor.app` (macOS), `SheepRazor.exe` with its DLLs
  (Windows) or `SheepRazor` (Linux);
- `Guest Extensions`: `SheepRazor RAVE.bin` and `SheepRazor OpenGL.bin`,
  in MacBinary format, for the guest's Extensions folder. Use the ones
  that came with the emulator you run;
- this README and COPYRIGHT, and on Windows and Linux a short
  `README-Windows.txt` or `README-Linux.txt`. SDL3 is inside the macOS
  app and the Windows zip, with its licence.

The steps below are for macOS; what differs on Windows and Linux is under
[Start the VM](#3-start-the-vm).

### What you need

Neither a ROM nor Mac OS is included, and neither may be added to this
repository.

- **A ROM file** that belongs to the system you run. It is the file
  "Mac OS ROM" from a System Folder: a text header that begins
  `<CHRP-BOOT>`, then the ROM itself.

  | Guest | ROM file | Tried here |
  |---|---|---|
  | Mac OS 9.0.4 (and 8.6) | The "Mac OS ROM" of a Mac OS 8.5 or 8.6 CD. The one used here is 1,945,746 bytes | The most tested |
  | Mac OS 9.1, 9.2.1 | The "Mac OS ROM" in the System Folder of that system's CD | Both CDs start up to the Finder. The 9.2.1 CD installs (Getting started, step 6: 6 of 6 installations with the JIT on); installing from the 9.1 CD has not been tried |
  | Mac OS 9.2.2 | The "Mac OS ROM" in the System Folder of a 9.2.2 CD (2,762,586 bytes here), or the one an installed 9.2.2 has in its System Folder (2,578,126 bytes) | Installs from the CD and runs. An eMac's 9.2.2 ROM file (2,782,462 bytes) works too |

  The two kinds do not mix. Mac OS 9.2.2 with the first ROM says "This
  startup disk will not work on this Macintosh model", and 9.0.4 with a
  9.2.2 ROM stops at "unimplemented trap". Other ROM files have not been
  tried.

  hfsutils (`brew install hfsutils`) copies the file out of a CD image;
  `-r` takes the file's data alone, which is what `rom` wants:

  ```
  hmount /path/to/MacOS-CD.iso
  hcopy -r ":System Folder:Mac OS ROM" /path/to/NAME.sheepvm/ROM
  humount
  ```

- **Mac OS:** an install CD image, or a disk image with the system
  installed.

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
- The JIT is on by default in every build that has one: the AArch64 JIT on
  Apple silicon and Linux on arm64, the x86 one (dyngen) on Intel Macs,
  Windows and Linux on x86-64 (but see the Linux section: the 0.3.1 x86-64
  download does not start a guest with it; main does). `jit false` turns it off; a build without a
  JIT starts with it off.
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
Install onto it, then remove the `cdrom` and `bootdriver` lines and put
`screen seamless` back.

hfsutils can also format the disk on the Mac:
`hformat -l "Macintosh HD" disk.hfv`. Mac OS 8.6 and 9.2.2 install onto
such a disk; installing 9.0.4 onto one has not been tried yet.

If you already have a disk image with Mac OS installed, put it in the
folder instead. Step 4 is simplest when it is HFS too.

#### Mac OS 9.1 to 9.2.2

These steps were run on 2026-12-22 on an Apple silicon Mac, with a
Mac OS 9.2.2 CD image and the ROM file from that CD, with the JIT on and
with it off.

1. Take the ROM file from the CD image, as under
   [What you need](#what-you-need).
2. Make the disk and format it on the Mac:

   ```
   cd /path/to/NAME.sheepvm
   mkfile -n 1g disk.hfv
   hformat -l "Macintosh HD" disk.hfv
   humount
   ```

   Mac OS 9.2.2 takes about 300 MB of it. Without hfsutils, leave the
   file blank: the CD's Finder offers to initialize it, as Mac OS
   Standard.
3. In `prefs`, set `screen win/1024/768` and add:

   ```
   cdrom /path/to/MacOS-9.2.2-CD.iso
   bootdriver -62
   ```

4. Start the VM. The CD's Finder is up in about a minute, with
   "Macintosh HD" on the desktop.
5. Open the installer. On its last page, "Install Software", click
   Options and clear **Update Apple Hard Disk Drivers**, then click
   Start. With that box ticked the installer stops for good at "Updating
   Apple hard disk drivers", and its Cancel button does not get it back.
6. Wait. The progress bar can stand still for some minutes and then go
   on by itself. Since 2026-12-26 the first installer, "Install Mac OS
   9.2.1", has not done so here (6 installations of 6, with the JIT on).
   The second, "Update to Mac OS 9.2.2", has not been tried since.
   Before that the installer stood still at the start or part-way, for
   up to ten minutes, in five installations of six; the one that did
   not, with `jit false`, took under five minutes.
7. The CD used here installs 9.2.1 and has a second installer, "Update
   to Mac OS 9.2.2". Run it the same way, with the same box cleared.
8. Quit the installer and choose Special > Shut Down. Remove the `cdrom`
   and `bootdriver` lines, put `screen seamless` back if you want it, and
   start the VM again. The Mac OS Setup Assistant opens the first time.

One CD image can be open in one emulator at a time: a second emulator
given the same file shows the flashing question mark.

An eMac restore CD refuses to install on anything but an eMac. A disk
installed elsewhere (on a real Mac or in another emulator) starts as
well; such a disk is usually Mac OS Extended, so see step 4 for how to
get the extensions onto it.

What has been tried on 9.1 to 9.2.2, and what has not:

- **Starting up:** 9.2.2 reaches the Finder with and without the JIT on
  macOS (Apple silicon), on Windows (64-bit and 32-bit) and on Linux
  (arm64; x86-64 without the JIT). Shut Down and Restart work. On an
  Intel Mac, 9.1 to 9.2.2 do not start yet: the emulator quits about a
  second in (found under Rosetta 2, where 9.0.4 boots).
- **Sound** plays through the system's own Built-in output. Sound input
  is not done. The Sound control panel's Output tab says "No settings for
  this device".
- **OpenGL:** our test program draws on 9.2.2. **RAVE:** the engine
  registers with the system. No game has been run with either on these
  systems yet.
- **Seamless mode** starts and follows the guest's windows on 9.2.2 in
  test runs with the windows hidden. Nobody has used it by hand there.
- **Networking** (`ether slirp`): the guest starts with it; nothing in the
  guest has used the network yet.
- **Game controllers:** not tried.

### 3. Start the VM

```
open -a /path/to/SheepRazor.app --args /path/to/NAME.sheepvm
```

**Windows.** Unpack the zip and keep the DLLs beside `SheepRazor.exe`.
There is no `.sheepvm` folder and no settings window: the emulator reads
the file `SheepShaver_prefs` in the folder it is started from, or the file
named on the command line:

```
SheepRazor.exe --config C:\path\to\prefs
```

It takes the same settings as above, with Windows paths in `rom`, `disk`
and `cdrom`. Any tool that makes an empty file of the right size makes
the disk image, for example `fsutil file createnew disk.hfv 1073741824`
(run on Windows 11);
let the guest initialize it when it starts from the CD, as in step 2.
hfsutils has not been tried on Windows, so copy the extensions in with a
second disk image made on a Mac or on Linux (step 4), or prepare the whole
disk there. Desktop mode (Ctrl-F2) is on macOS only.

**Linux.** Install SDL 3, then:

```
./SheepRazor /path/to/NAME.sheepvm
```

There is no settings window; edit `prefs` by hand. Use a window
(`screen win/1024/768`): seamless mode has not been tried on Linux. The
JIT is on by default on arm64 (`jit false` turns it off). With the 0.3.1
x86-64 download keep `jit false`: on 2026-12-28 that file, with its default
prefs (the JIT on), stopped Mac OS 9.0.4 on illegal instructions after about
two seconds and left 9.2.2 at full CPU, and with `jit false` both reached
the Finder and shut down. A build from the source of the same day (main)
booted both with the JIT on, 2 boots each, and passed the instruction tests
with its JIT legs, so a later download should not need the advice. `truncate -s 1G disk.hfv` makes the
blank disk, and your distribution's hfsutils, if it has one, the rest.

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
   file is not there. Mac OS 9.0.4 and 9.2.2 both have it. Mac OS 8.6 has
   no OpenGL of its own, and our library works there alone. Apple's
   OpenGL 1.0, from the 8.6 CD's Macintosh SW folder, also installs; move
   its OpenGLLibrary out in the same way. Programs that also need Apple's
   OpenGLMemory, such as the Quake III demo, need OpenGL 1.0 installed
   for it. Its OpenGLUtility (GLU) works with our library, as 9.0.4's
   does.
4. Start the VM again. In the Monitors control panel, choose Thousands or
   Millions of colours: RAVE and OpenGL need them.

**A Mac OS Extended disk.** hfsutils cannot write it, so carry the files
in on a small second disk (checked with 9.2.2):

```
mkfile -n 20m transfer.hfv
hformat -l Transfer transfer.hfv
hcopy -m "Guest Extensions/SheepRazor RAVE.bin" :
hcopy -m "Guest Extensions/SheepRazor OpenGL.bin" :
humount
```

Add a second line, `disk /path/to/transfer.hfv`, to `prefs` and start the
VM. A disk named Transfer is on the guest's desktop. Drag the two files
from it onto the System Folder icon and accept the Finder's offer to put
them into the Extensions folder. Then open the Extensions folder and drag
Apple's OpenGLLibrary out of it, to the top of the disk for example, and
restart the guest.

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
- **Apple's Core Audio example software** (Copyright 2004 Apple Computer,
  Inc.) and Daniel Sumorok: Basilisk II's macOS sound code
  (`AudioDevice.cpp`, `AudioDevice.h`, `AudioBackEnd.cpp`,
  `AudioBackEnd.h`) comes from upstream, with its licence headers kept. The
  first two stay under Apple's licence, the others under the GNU GPL as their
  headers say.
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

Mac OS 9.1 to 9.2.2
- A pseudo-kernel in the emulator stands in for the NanoKernel of the
  later NewWorld ROMs: tasks, queues, semaphores, timers, interrupts,
  Shut Down and Restart.
- An AWACS sound chip and its DBDMA channel, which those systems' own
  built-in sound output drives.

CPU
- The AArch64 JIT from macemu-jit, on by default in a build that has it (`jit false` turns it off). Changes here:
  - It works within the W^X rules of macOS.
  - It is built in on Linux on AArch64 too.
  - When guest code changes, only the compiled blocks over that code are
    dropped.
  - A guest store over compiled code drops that code.
  - Fixes to condition-register and branch handling.
- Upstream's x86 JIT (dyngen) also runs on 64-bit Windows, with its code
  cache writable or executable, never both.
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

Time
- The guest's time zone is the host's: each start puts it, and a city in
  it, in PRAM's location record, so Mac OS Extended dates match the host
  (`hostzone false` turns it off).

Shared folders (ExtFS)
- No folder is shared unless the prefs name one with `extfs`; upstream
  shares the host's whole file system by default.
- The volume is named after the shared folder, or set with `extfsname`.
- The volume's modification date follows changes made on the host.

Testing
- `testctl`: a loopback control channel for scripted tests (mouse, keys,
  screenshots, registers, frame rates).
- Host-side scenario tests, and tools that read the guest's window list.

## Requirements

- A "Mac OS ROM" file and a copy of Mac OS 9.0.4, or of 9.1 to 9.2.2 (see
  [What you need](#what-you-need)). Neither is included, and neither may
  be added to this repository.
- To build: SDL3, GMP and MPFR. To run a download: see
  [Download](#download).
- On an Intel Mac, or on Windows or Linux on an Intel or AMD processor:
  SSE3. Intel's processors have it from the Pentium 4 of 2004 and the
  Core of 2006 on, AMD's from the Athlon 64 of 2005 on, and every Intel
  Mac has it; the Pentium M does not. Without it the emulator stops at
  start and says so.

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

### Linux

On the host itself, with `autogen.sh` and `make`:
[AGENTS.md](AGENTS.md#linux) has the packages and the commands. The
result is `SheepRazor`.

### Windows

`tools/windows/build-win64.sh SDL3_PKG BUILD_DIR` builds `SheepRazor.exe`
in a copy of the tree and puts `SDL3.dll` and the compiler's runtime DLLs
beside it. It runs in an MSYS2 MINGW64 shell, or on macOS or Linux with
the MinGW-w64 cross compiler. `SDL3_PKG` is SDL's own MinGW development
package, unpacked. `HOST=i686-w64-mingw32` in the environment makes the
32-bit one. [AGENTS.md](AGENTS.md#windows) has the details. Seamless mode
runs on Windows 11, with less tested there than on macOS (PLAN.md, "Host
platforms").

Other hosts are as in [README.upstream.md](README.upstream.md).

## Settings

In the prefs file:

| Setting | Effect |
|---|---|
| `screen seamless` | Seamless mode: one host window per guest window |
| `screen seamless/overlay` | The earlier stage: one transparent window carries all guest windows |
| `screen win/W/H` | The whole guest screen in one window, W by H |
| `ramsize BYTES` | The guest's memory. The default, 16 MB, is too little; 268435456 is 256 MB |
| `cdrom /path/to/image` | A CD image. `bootdriver -62` starts up from it |
| `disk /path/to/image` | A hard disk image; more lines add more disks |
| `ether slirp` | Networking for the guest through the host's own connection |
| `nosound true` | No sound. On Mac OS 9.1 to 9.2.2 the sound hardware is then left out, and the system plays nothing |
| `idlewait false` | Keep the emulator running while the guest is idle. The default, `true`, lets it sleep then |
| `frameskip N` | Look for changes in the guest's screen every Nth refresh: 60 a second in window mode, 120 in seamless mode on a display of 100 Hz or more. The default is 1 here; upstream's is 8 (7.5 a second in window mode) |
| `hardcursor false` | In window mode, QuickDraw draws every pointer into the frame, as upstream does. The default, `true` (SDL 3 builds; SDL 2 builds have no default), lets the host draw each pointer it can show exactly. Ctrl-F5 does not grab the mouse while the host draws the pointer |
| `displays N` | Guest displays in seamless mode, 1 to 4; without it, one per host display at startup (macOS) |
| `autodesktop false` | In seamless mode, full-screen programs stay among the host's windows instead of switching to desktop mode |
| `seamlessmodes false` | In seamless mode, offer only the display's size, not the standard smaller ones (640x480 to 1600x1200) shown scaled to fit (macOS; not yet on Windows) |
| `hostzone false` | Leave the guest's time zone, in its PRAM, as the guest set it. By default each start gives it the host's zone and a city in it, so that Mac OS Extended dates match the host's. Turning it off does not undo what earlier starts wrote |
| `rightclick false` | A host right-click goes to the guest as a second mouse button, which Mac OS 9 ignores, instead of Control-click; no contextual menu (default on; window and seamless modes) |
| `strict true` | For finding faults: the emulator ends where the guest runs an illegal instruction or reaches memory that is not there, with the registers on standard error and a core or the system's crash report, whatever the two items below say. `strict false` turns it off in a build that has it on (Xcode's Debug configuration, `configure --enable-strict`). `SS_STRICT=1` or `0` in the environment overrides both |
| `ignoreillegal false`, `ignoresegv false` | Stop at a guest's illegal instruction, or at its access to memory that is not there, with a report. By default (`true`) the first such fault at each place gets a line on standard error and the guest goes on |
| `windowsizes false` | In window mode, offer the guest only the window's size and the smaller standard ones. By default the standard sizes that fit on the host display (640x480 to 1600x1200) and the display's own size are offered too, held back until the guest has picked its start-up mode, so that it starts at `screen win/W/H`; the guest picks one in its Monitors panel and the window takes that size (not yet on Windows) |
| `rave true` | Offer the guest the RAVE engine (`ravegpu false` draws on the CPU) |
| `opengl true` | Offer the guest OpenGL |
| `gamma false` | Show the screen as the guest wrote it, whatever gamma ramp it sets: no fades. By default the screen, the pointer and seamless mode's windows go through what a ramp changes from the one Mac OS sets when it starts. With it off, OpenGL's pictures alone go through the ramp, and `glgamma false` turns that off too |
| `gamepad true` | Trial: offer the host's game controllers to InputSprocket games |
| `jit false` | The JIT: on by default in every build that has one (the AArch64 one on Apple silicon and Linux on arm64, the x86 one, dyngen, on Intel Macs, Windows and Linux on x86-64); `jit false` turns it off. A build without a JIT starts with it off |
| `extfs /path/to/folder` | A folder of the host, shown in the guest as a volume. Without it, no folder is shared (since 2026-12-25; before, the host's whole file system was) |
| `extfsname NAME` | Name of the shared-folder volume; without it, the folder's name |
| `testctl PORT` | The test control channel on 127.0.0.1; off by default |
| `nocdrom true` | No CD-ROM driver in the guest |
| `nonet true` | No Ethernet in the guest |
| `noclipconversion true` | Clipboard text is not converted between the Mac's and the host's |
| `sdl_vsync true` | SDL 3 builds: the host's renderer waits for vertical sync (set off on Windows) |
| `sound_buffer N` | SDL 3 builds: the audio buffer is 4096 frames shifted right by N |
| `swap_opt_cmd true` | Swaps Option and Command on the host's keyboard (on by default except on macOS) |
| `screenmodes N`, `windowmodes N` | Bitmaps of the full-screen and window modes offered (SDL 3); the look-up order is `screen`, then these |
| `init_grab true` | SDL 3 builds: the mouse is grabbed at start |
| `redir RULE` | Port forwarding for slirp; one rule per `redir` line |
| `keyboardtype N` | The ADB keyboard type; the default is 5 |
| `name_encoding N` | macOS: the encoding of file names in the shared folder, as a CoreFoundation encoding number |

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

Set `screen seamless` in the prefs file (macOS; less tested on Windows; made
for a Mac OS 9.0.4 guest, and only started in test runs on 9.2.2).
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
