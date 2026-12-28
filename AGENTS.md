# AGENTS.md

Guidance for AI agents (and people) building, configuring and debugging
SheepRazor. `CLAUDE.md` is a symbolic link to this file.

SheepRazor is a fork of SheepShaver, the PowerPC Mac emulator. It runs
Mac OS 9.0.4, and Mac OS 9.1 to 9.2.2 on a pseudo-kernel of its own, and
adds:

- seamless mode: guest windows as host windows;
- a RAVE engine and an OpenGL library for the guest, both drawn on the host GPU;
- an AArch64 JIT, for Apple silicon and Linux on AArch64 (x86 hosts keep
  upstream's dyngen JIT, which now runs on 64-bit Windows too);
- sound hardware for Mac OS 9.1 to 9.2.2;
- a scripted test channel.

Read these alongside this file:

- [README.md](README.md): the feature list and the settings table.
- [PLAN.md](PLAN.md): the plan: architecture, what is done, open faults, next steps, planned work and decisions. Read it before you investigate anything. The full log up to 2026-12-11, with measurements and session notes, is in git history: `git show 527f7d1e:PLAN.md`.
- [COPYRIGHT](COPYRIGHT): credits, and the list of files changed from upstream.

## Where it runs

| Host | State |
|---|---|
| macOS on Apple silicon | Main platform. Every feature is built and tested here. Mac OS 9.0.4 and 9.2.2 boot with and without the JIT, in window and seamless mode. |
| macOS on Intel | Upstream supports it. The released macOS app is universal. An x86_64 build passes the instruction tests under Rosetta 2 on Apple silicon, on the interpreter and the dyngen JIT (2026-12-22). Under Rosetta 2, Mac OS 9.0.4 reaches the Finder and shuts down with and without the JIT (2026-12-25). Mac OS 9.1 to 9.2.2 do not start there: the emulator leaves after about 1 s with `NewWorld: cannot detach the second kernel page` (PLAN.md, Open faults). Not run on Intel hardware. |
| Linux on AArch64 | Built and booted on a Raspberry Pi 5 (Debian 13), with and without the JIT, in window mode on X11 (under Xvfb), on Wayland and XWayland (in a headless labwc), and with no display. Sound (PipeWire), slirp networking, RAVE and OpenGL (on the GPU through Vulkan) work there. Not tried on a physical display; seamless mode not tried. See PLAN.md, "Host platforms". |
| Linux on x86-64 | Built and booted on Arch Linux (GCC 16) and on WSL2 Ubuntu 24.04 (GCC 13), with no display: 9.0.4 and 9.2.2 reach the desktop with and without the dyngen JIT, which runs on a stock kernel with `./configure`'s defaults (2026-12-22; Build, Linux). On the first, 9.2.2 failed as the Finder started in about 1 start in 30, with or without the JIT, until a guest Ethernet driver fix (2026-12-24): 0 of 408 starts failed with it, 6 of 408 before, and 0 in about 2,000 starts on x86-64 since (PLAN.md, Done and Open faults). The instruction tests pass on the interpreter and the dyngen JIT (2026-12-22). Not tried on a display. |
| Windows (MinGW, 32-bit) | Built and run on Windows 11 on 2026-12-08: a guest ran, and RAVE drew through Direct3D 12 and Vulkan (PLAN.md, "Host platforms"). The build produces `SheepRazor.exe`; on 2026-12-10 it booted 9.0.4 there in window mode and in seamless mode. The instruction tests pass there on the interpreter and the dyngen JIT (2026-12-12). Mac OS 9.2.2 boots there with and without the JIT, in window and seamless mode (2026-12-21, over SSH). |
| Windows (MinGW, x86-64) | Cross-built from macOS, with the dyngen JIT (W^X code cache). The instruction tests pass on its interpreter and its JIT (2026-12-12). On Windows 11, 9.0.4 and 9.2.2 boot in window and seamless mode, with and without the JIT, and 9.2.2 plays sound (2026-12-21, over SSH with the software renderer: 25 starts of 9.2.2 with the JIT, none failed). The Quake III demo's timedemo runs at about 170 frames a second with the JIT and 71 without. Not tried on a physical display or with real audio output. |
| Haiku | Not ported. |

An x86 host needs SSE3. Intel's processors have it from the Pentium 4
of 2004 and the Core of 2006 on, AMD's from the Athlon 64 of 2005 on, and
every Intel Mac has it; the Pentium M does not. The OpenGL, RAVE and
GPU code is compiled for it (`GRAPHICS_CXXFLAGS` in the Unix and Windows
`configure.ac`; on 32-bit hosts it also computes in SSE instead of on
the x87), and the emulator stops at start with a message on a processor
without it (`host_cpu_check.h`). The CPU core keeps its own flags.

Guest OS: Mac OS 9.0.4, which has had most of the testing, and Mac OS 9.1
to 9.2.2. The later systems need the later NewWorld ROM file that belongs
to them; the emulator sees which kind it was given and, for the later
kind, stands in for the ROM's NanoKernel with its pseudo-kernel and
provides the sound hardware those systems drive (PLAN.md, "NewWorld ROMs
and Mac OS 9.2.2"). 9.2.2 reaches the Finder with and without the JIT on
every host in the table that has run a guest, except macOS on Intel,
where 9.1 to 9.2.2 do not start yet. Seamless mode reads the
guest's own window structures, which were worked out on 9.0.4. On 9.2.2
it starts and follows the Finder's windows in hidden test runs; it has
not been used by hand there. "Guest setup" below says what else has and
has not been tried on 9.1 to 9.2.2.

## What the user must provide

Ask the user for these. Do not download them, and never add them to the
repository or to a bug report.

- **A ROM file** of the kind the system needs. Both kinds are NewWorld
  "Mac OS ROM" files: a text header that begins `<CHRP-BOOT>` and is
  described as "MacROM for NewWorld", then the ROM.
  - **For Mac OS 9.0.4 (and 8.6):** the 9.0.4 VMs here use a file of
    1,945,746 bytes, whose header names the machines `iMac,1 PowerMac1,1
    PowerBook1,1`. Upstream documents taking such a file from the System
    Folder of a Mac OS 8.5 or 8.6 CD.
  - **For Mac OS 9.1 to 9.2.2:** the "Mac OS ROM" file of that system,
    whose header says `MacRISC`. Tried here, by the NanoKernel version
    the emulator reports at start (`NewWorld: NanoKernel vNN.NN ROM`):

    | From | Size in bytes | NanoKernel | Tried |
    |---|---|---|---|
    | The Mac OS 9.1 CD's System Folder | 2,448,470 | v02.21 | The CD boots to the Finder; so does the installed 9.2.2 with it |
    | The Mac OS 9.2.1 CD's System Folder | 2,552,522 | v02.24 | The CD boots to the Finder; so does the installed 9.2.2 with it |
    | The Mac OS 9.2.2 CD's System Folder | 2,762,586 | v02.27 | The CD boots; 9.2.2 installs from it and runs (2026-12-22) |
    | The System Folder that CD's installers make | 2,578,126 | v02.27 | Boots the installed 9.2.2 |
    | An eMac's 9.2.2 | 2,782,462 | v02.28 | The 9.2.2 test disks here boot with it, on every host |

    Other ROM files of this kind have not been tried. The 25-second
    search for a network disk at start is cut to 1 second in all five
    (PLAN.md, "NewWorld ROMs and Mac OS 9.2.2").
  - The two kinds do not mix (one boot each, 2026-12-22): 9.2.2 with
    the 1,945,746-byte file says "This startup disk will not work on
    this Macintosh model", and 9.0.4 with the 9.2.2 CD's file stops with
    "unimplemented trap" at "Welcome to Mac OS".
  - hfsutils takes the file out of a CD image: `hmount CD.iso`, then
    `hcopy -r ":System Folder:Mac OS ROM" ROM` and `humount`. `-r`
    copies the data fork alone, which is the file `rom` wants. Work on a
    copy of the image.
  - Upstream also takes a 4 MB Old World ROM image from a PCI Power Mac;
    that has not been tried on this fork.

  The user should own the machine or CD the ROM comes from.
- **Mac OS 9.0.4, or 9.1 to 9.2.2:** an install CD image, or a disk image
  with the system already installed. An eMac restore CD installs only on
  an eMac; use a retail CD.
- **A disk image for the guest.** Mac OS Standard (HFS) is the
  convenient format: hfsutils, which copies our guest plug-ins in, cannot
  write Mac OS Extended (HFS+). The 9.0.4 test disks are 1 GB HFS images.
  The 9.2.2 test disks are 4 GB images with a partition map and a Mac OS
  Extended volume, installed on another emulator's full machine; they
  boot, and "Guest setup" has the way to get files onto such a disk.
- **The software to run,** from its own media, for example a game that
  uses RAVE or OpenGL.

## Build

### macOS (Apple silicon)

Needs:

- Xcode;
- Homebrew under `/opt/homebrew`, with `brew install sdl3 gmp mpfr`;
- Python 3, for the guest plug-ins;
- `brew install hfsutils`, to copy files into disk images.

Ask the user before you install anything.

```
cd SheepRazor/src/MacOSX
xcodebuild build -project SheepShaver_Xcode8.xcodeproj -scheme SheepShaver \
    -configuration Release ARCHS=arm64 ONLY_ACTIVE_ARCH=YES -derivedDataPath build
```

The result is `SheepRazor/src/MacOSX/build/Build/Products/Release/SheepRazor.app`.
`build/` is ignored by git, and so is any `build-NAME/`. Use a fresh
`-derivedDataPath` for each variant you keep (`build-jitverify`, say), so
that builds do not overwrite one another.

The JIT checker build adds `OTHER_CFLAGS=-DPPC_A64_JIT_VERIFY=1`. It is slow
and meant only for finding miscompiled code (see Diagnosis).

### Linux

Checked on AArch64 (Debian 13 on a Raspberry Pi 5) and on x86-64 (Arch
Linux; Ubuntu 24.04 in WSL2), both without a display. Build on the host
itself.
The packages below are the ones the Pi lacked; it already had
build-essential and pkg-config.

```
sudo apt-get install --no-install-recommends autoconf automake libtool \
    libsdl3-dev libgmp-dev libmpfr-dev
cd SheepRazor/src/Unix
./autogen.sh --with-sdl3 --with-gtk=no
make -j4
```

The result is `SheepRazor` in that folder.

- Without `--with-sdl3` the build uses SDL2, and the new features need SDL3.
  Debian's SDL 3.2 is enough.
- `--with-gtk=no` leaves out the prefs editor; use `nogui true`.
- On x86-64, configure picks direct addressing with an offset of 64 KB
  (`direct,0x00010000`), the stock `vm.mmap_min_addr`: guest address 0 is
  host address 0x10000. No root setting is needed, and the dyngen JIT is
  built in and on by default (`jit false` turns it off).
  - The dyngen ops are compiled by the C++ compiler during the build,
    with that offset in them (GCC 13.3 and 16.2 tried). An op that the
    compiler lays out in a way dyngen cannot copy stops the build with
    dyngen's message naming the op; `--enable-jit=no` builds without.
  - Everything the JIT's code reaches lies below 2 GB: the guest's first
    1.66 GB from 0x10000, the code cache above it, the executable at
    0x78048000 (`ldscripts/linux-x86_64.ld`). The guest's areas are
    reserved at start-up (`vm_low.h`), so neither the kernel nor malloc
    places anything in them. `tests/vmalloc/run.sh` checks the layout,
    and on Linux on x86-64 the reservation itself.
  - After a compiler change, run `tests/spinlock/run.sh --obj
    SheepRazor/src/Unix/obj`: it reads the built ops and fails if the
    compiler moved a spinlock's release in front of the store it guards.
  - `ERROR: Cannot reserve guest memory at 0x10000` at start: the host's
    `vm.mmap_min_addr` is above 65536. Configure with
    `--enable-addressing=direct,OFFSET` (a multiple of the page size, at
    or above that limit and at most 0x0a000000).
  - `--enable-addressing=real` builds as before, with the precompiled
    ops, for a host whose `vm.mmap_min_addr` is 0 (set as root).
    `--with-dgcc=precompiled` with direct addressing leaves the JIT out:
    the precompiled ops add no offset to guest addresses.
  - 32-bit x86 is unchanged (real addressing, precompiled ops) and was
    not built: neither test host has a 32-bit C library or SDL3.
- On AArch64, configure picks direct addressing at 0x4000000000 and
  builds the AArch64 JIT in. The offset fits kernels with 39-bit user
  addresses (4 KB pages) as well as 47-bit ones (16 KB pages); the 4 KB
  case was tested only as a KVM guest. `--enable-addressing=direct,OFFSET`
  picks another.
- If the emulator exits at once with status 1 and `ERROR: Cannot create
  the SDL renderer` (or window) on standard error, SDL could not make it: on
  Linux it asks for the `opengl` renderer. Try `sdlrender software` in
  the prefs. SDL2 builds still exit with status 0 and no message.
- Crash data: with `ulimit -c unlimited`, a core goes where
  `/proc/sys/kernel/core_pattern` says (the working directory when it is
  `core`, else `coredumpctl`). Read it with `gdb -batch -ex 'thread
  apply all bt' BINARY CORE`. A memory fault that the emulator's own
  handler does not skip prints `SIGSEGV`, the host pc and the PowerPC
  registers on standard error, then quits, with no core. One it means to
  skip but cannot (Diagnosis, Crashes and hangs, guest faults) prints
  its own `SIGSEGV:` line and the registers, and leaves a core.
- Makefile.in has no header dependencies. After editing a header, delete
  the objects that use it.
- hfsutils is not packaged in Debian 13; prepare disk images elsewhere.
- Without a display, `SDL_VIDEO_DRIVER=offscreen SDL_AUDIO_DRIVER=dummy`
  runs the guest headless at 1024×768. Use testctl's `shot` to see the
  screen. To check the X11 path without a display, run under Xvfb
  (`apt-get install xvfb`; `Xvfb :99 -screen 0 1280x1024x24`, then
  `DISPLAY=:99 SDL_VIDEO_DRIVER=x11`). For Wayland and XWayland, run a
  compositor of your own with wlroots' headless back end, for example
  `WLR_BACKENDS=headless labwc -s COMMAND`, with `SDL_VIDEO_DRIVER`
  `wayland` or `x11` inside it; `grim` takes its picture. Give it a
  runtime directory of its own (`XDG_RUNTIME_DIR`) when a VNC server
  attaches to the desktop user's compositors.

Upstream's notes are in [README.upstream.md](README.upstream.md).

### Windows

MinGW32 under MSYS2, as in README.upstream.md. After a checkout on
Windows, the symbolic links in `SheepRazor/src/Windows` come out as
one-line text files. Replace them with their targets; `make links` does not
cover them all.

Cross-building from macOS also works:

- Homebrew's `mingw-w64` and SDL's own SDL3 MinGW development package
  (`SDL3-devel-*-mingw.tar.gz`), unpacked outside the tree;
- `PKG_CONFIG_LIBDIR` set to the package's `i686-w64-mingw32/lib/pkgconfig`;
- in `SheepRazor/src/Windows`: `aclocal`, `autoconf`, `autoheader`, then
  `./configure --host=i686-w64-mingw32 --with-sdl3` and `make`.
  `aclocal` needs a definition of `AM_PATH_GTK_2_0`; without GTK, a stub
  `AC_DEFUN([AM_PATH_GTK_2_0],[$3])` in an `-I` folder will do.

Put `SDL3.dll` beside the executable, with the compiler's runtime: that
toolchain links `libgcc_s_sjlj-1.dll`, which needs the toolchain's
32-bit `libwinpthread-1.dll` beside it too (a 64-bit one found on the
path gives error 0xc000007b at start); a native MSYS2 MINGW32 build needs
`libgcc_s_dw2-1.dll` and `libwinpthread-1.dll`.

A 64-bit build cross-builds the same way with `x86_64-w64-mingw32` in place
of `i686-w64-mingw32`. It has the dyngen JIT (see Diagnosis, JIT). Beside it go the package's
64-bit `SDL3.dll` and the toolchain's `libgcc_s_seh-1.dll` and
`libwinpthread-1.dll`. `tools/windows/build-win64.sh SDL3_PKG BUILD_DIR`
does all of it in a copy of the tree and puts the three DLLs beside the
executable. It also runs in an MSYS2 MINGW64 shell, and with
`HOST=i686-w64-mingw32` in the environment it makes the 32-bit build
with its DLLs. The release zips are made with it. They need nothing
installed on Windows 11: besides those DLLs the executable imports only
libraries that come with Windows.

Its guest memory is one block below 2 GB (`MEM_BULK`), with the kernel
pages and the NewWorld areas mapped past its end at the block's start plus
their guest addresses. `tests/vmalloc/run.sh` checks the record of which
parts of the block are given out (`vm_bulk.h`); it runs on any host.
(Linux on x86-64 needs no such block: it maps guest memory at fixed
addresses, 64 KB up; see Linux above.)

Do not add members in front of existing ones in `powerpc_cpu` or
`powerpc_block_info`. The Windows build uses precompiled dyngen templates
with those structures' offsets built in. New members go at the end.

### Guest plug-ins and shaders

```
python3 tools/rave/mkplugin.py     # writes "SheepRazor RAVE.bin"
python3 tools/gl/mkgllib.py        # writes "SheepRazor OpenGL.bin"
python3 tools/gamepad/mkdriver.py  # writes "SheepRazor Gamepad.bin" and "Gamepad Probe.bin"
```

`mkgllib.py` also rewrites `SheepRazor/src/opengl/gl_functions.inc` from
`tools/gl/functions.txt`. If `functions.txt` is unchanged, the file comes
out the same. Both plug-ins are MacBinary files. Each only jumps into the
emulator, and both refuse to load anywhere else.

`tools/gpu/mkshaders.py` regenerates `SheepRazor/src/gpu/gpu_shaders.h`.
Run it only after editing the HLSL in `tools/gpu/shaders`. It needs
`glslangValidator` and `spirv-cross`, plus a signing `dxc` (`--dxc PATH`)
for Direct3D. The header is checked in, so a normal build needs none of
these tools.

### Icons

`python3 tools/icon/mkicons.py` rebuilds the application and `.sheepvm`
icons for macOS and the application icon for Windows from
`tools/icon/sheep.png`, the logo's sheep at one pixel per logo cell. It
needs Pillow. The results are checked in. To see the macOS 26 icon as the
system draws it, use Icon Composer's `ictool` (inside Xcode's
`Icon Composer.app`) on `SheepRazor/src/MacOSX/SheepShaver.icon`.

## Configure

A VM is a folder named `NAME.sheepvm` that holds a `prefs` file. The ROM and
disk are usually kept in the same folder. Start it with the folder as the
argument:

```
open -a /path/to/SheepRazor.app --args /path/to/NAME.sheepvm
/path/to/SheepRazor.app/Contents/MacOS/SheepRazor /path/to/NAME.sheepvm   # stderr in the terminal
```

Without a VM folder, the prefs are read from `~/.sheepshaver_prefs`. On
Linux the binary takes the folder the same way (`./SheepRazor
/path/to/NAME.sheepvm`). On Windows there is no VM folder:
`SheepRazor.exe` reads `SheepShaver_prefs` in the folder it is started
from, or the file given with `--config PATH`. A starting point, close to
the VMs used here:

```
rom /path/to/NAME.sheepvm/ROM
disk /path/to/NAME.sheepvm/disk.hfv
ramsize 268435456
screen seamless
gfxaccel true
idlewait true
nogui true
ether slirp
```

`ramsize` is in bytes. The default is 16 MB, which is too little; the
VMs here use 256 MB.

`frameskip` sets how often the guest frame is checked for changes, which
are then copied to the host: every `frameskip` refreshes, 60 a second in
window mode (`screen win/W/H`), and in seamless mode 120 a second on a
display of 100 Hz or more. This fork's default is 1; upstream's, 8,
gives 7.5 frames a second in window mode. While the frame stays the same
and no input comes in, the check slows to 15 a second.

`idlewait true` lets the emulator sleep when the guest calls
SynchIdleTime with no event waiting, which Mac OS does on every
WaitNextEvent. A guest that has run for 2 ms since its last such call is
taken to be working and is not put to sleep. `SS_IDLE_BUSY_USEC=N` in
the environment sets that time in microseconds; 0 sleeps at every call,
as before 2026-12-21. Compare with 0 when idle CPU rises or a program's
frame rate drops.
A wake-up that comes while the emulation thread is running (most do) is
kept for the next such wait, which then returns at once. Two wake-ups
before one wait count as one, and one that comes just before a wait is
not lost (since 2026-12-27; `timer_unix.cpp`, `timer_windows.cpp`). The
cost is at most one extra trip round the guest's idle loop per wait.

| Feature | Prefs | Notes |
|---|---|---|
| Seamless mode | `screen seamless` | macOS. Ctrl-F2 shows the whole guest screen and goes back. A program that hides the guest's menu bar (a full-screen game) gets this desktop mode on its own until it shows the menu bar again; `autodesktop false` turns that off. The main display also offers the standard sizes below the display's (640x480 to 1600x1200), shown scaled to fit in desktop mode; `seamlessmodes false` offers the display's size only. `screen seamless/overlay` is the older single-window stage. `screen win/1024/768` is the plain window, useful for comparison. |
| More displays | `displays N` (1–4) | macOS. Without it, one guest display per host display at startup; `displays 1` keeps one. Desktop mode (Ctrl-F2) shows the main display only. |
| RAVE | `rave true` | Plug-in needed (below). `ravegpu false` draws on the CPU instead of the GPU. |
| OpenGL | `opengl true` | Plug-in needed (below). |
| Gamma ramps | on; `gamma false` turns them off | SDL 3 hosts. The screen is shown through what the guest's gamma ramp changes from the one Mac OS sets when it starts: fades, and ramps that games or Monitors set. With `gamma false`, only OpenGL's pictures go through the ramp, and `glgamma false` turns that off too. |
| JIT | `jit false` | On by default in every build that has a JIT: the AArch64 JIT on Apple silicon and Linux on AArch64, the dyngen JIT on Intel Macs, Windows and Linux on x86-64. `jit false` turns it off. A build without a JIT starts with it off. The Launcher app's New VM sets `jit true` on any Mac (its source only; PLAN.md, Open faults, says it does not build). |
| Shared folder | `extfs /path/to/folder` | Shows in the guest as a volume named after the folder. `extfsname NAME` sets another name. Without `extfs`, no folder is shared (since 2026-12-25; upstream shares `/`). |
| Game controllers | `gamepad true` | Trial. Driver needed (below). Each SDL gamepad becomes an InputSprocket device. Off by default. |
| Test channel | `testctl PORT` | Opens a control channel on 127.0.0.1, for scripts. Off by default; commands are listed at the top of `SheepRazor/src/seamless/testctl_commands.cpp`. |

## Guest setup

1. **Install Mac OS 9.0.4,** if the user has only the CD. The test disk
   here was installed this way from a 9.0.4 CD image.
   1. Make a disk image file of 1 GB or more (for example
      `mkfile -n 1g disk.hfv` on macOS, or `truncate -s 1G disk.hfv` on
      Linux).
   2. Set `disk` to that file and `cdrom` to the CD image, and add
      `bootdriver -62` to boot from the CD.
   3. When the guest offers to initialize the disk, accept, choosing Mac OS
      Standard if it asks, then run the installer.
   4. Remove `bootdriver` afterwards.

   Instead of step 3's initialization, the file can be formatted on the
   host: `hformat -l "Macintosh HD" disk.hfv`. Mac OS 8.6 and 9.2.2 were
   installed onto such a volume; installing 9.0.4 onto one has not been
   tried.

   **Mac OS 9.2.2** installs the same way from a retail CD image, with
   the ROM file from that CD (see "What the user must provide"). Run on
   2026-12-22 on macOS on Apple silicon, in window mode, with the JIT on
   and off, onto 1 GB disks made with `hformat`; four installations ran
   to the end, and one of them was started from its disk afterwards.
   What differs from 9.0.4:
   - On the installer's last page, click Options and clear "Update
     Apple Hard Disk Drivers" before Start. With it ticked the installer
     stays at "Updating Apple hard disk drivers" for good, and Cancel
     stays at "Stopping..." (2 of 2). The emulator then has to be
     stopped.
   - The installer can stand still for minutes, with the emulation
     thread asleep, and then go on by itself. Before 2026-12-26 it did
     so for 1.5 to 10 minutes, at the start or part-way (5 of 6
     installations, 2 of them stopped while they stood still; PLAN.md,
     "Fix wave"); the one that did not, with `jit false`, took under
     five minutes. Since `fix/pk-active-time` the first installer,
     "Install Mac OS 9.2.1", ran to the end with the JIT on in 6 of 6
     installations, and stood still at the start of the copy in 6 of 6
     with that change turned off (`SS_PM_ACTIVE_HOST=0`). The second,
     "Update to Mac OS 9.2.2", has not been run since: it may still
     stand still. Do not take that for a hang.
   - The CD used here holds "Install Mac OS 9.2.1" and "Update to Mac OS
     9.2.2": run both, each with the option cleared.
   - A blank disk left unformatted also works: the CD's Finder offers to
     initialize it, as Mac OS Standard.
   - Give each emulator its own copy of a CD image. A second emulator on
     the same file finds no CD and shows the question mark for good.
   - After Special > Shut Down, remove `cdrom` and `bootdriver`. The
     first start from the disk opens the Mac OS Setup Assistant. With
     the CD's ROM, each start shows the question mark for about 2.5
     seconds first (its search used to take 25 s; the timeout is now 1 s).

   Installing from the 9.2.1 CD ran to the end (see the 9.2.1 notes
   above). Installing from the 9.1 CD has not been tried. Both CDs
   boot to the Finder with their own ROM files and `bootdriver -62`. The
   9.1 CD image at hand was a raw image with 2352-byte sectors, which had
   to be cut to 2048-byte sectors first.

   README's [Getting started](README.md#getting-started) gives these steps
   for people. Keep the two in step.
2. **Sound:** remove `nosound` from the prefs. In the Sound control panel,
   under Output, select Built-in. A 9.0.4 system installed or run with
   `nosound` has no output selected, and some programs (Kid Pix, for one)
   then stop with an error about the sound channel. Mac OS 8.6 plays
   nothing until an output is chosen, and its Monitors & Sound control
   panel lists none: open the older Sound control panel, in Apple Extras >
   Sound Control Panel, and choose Built-in under Sound Out (checked on
   2026-12-24, with a fresh 8.6 install). Mac OS 9.1 to 9.2.2
   play through Apple's own built-in output on the emulated sound chip
   (SDL 3 builds; Diagnosis, "Sound on Mac OS 9.1 to 9.2.2"): the Output
   tab lists Built-in and says "No settings for this device", and sound
   plays. Sound input is not done.
3. **Monitors:** use Thousands or Millions of colours for RAVE and OpenGL.
   In seamless mode the guest's resolution follows the host display.
4. **RAVE and OpenGL plug-ins.** Shut the guest down with Special > Shut
   Down so the emulator quits, and copy the disk image first (`cp -c` on
   APFS). Then:

   ```
   hmount disk.hfv
   hrename ":System Folder:Extensions:OpenGLLibrary" ":OpenGLLibrary (Apple)"   # OpenGL only, if present
   hcopy -m "SheepRazor RAVE.bin" ":System Folder:Extensions:"
   hcopy -m "SheepRazor OpenGL.bin" ":System Folder:Extensions:"
   humount
   ```

   This block was checked on a copy of a clean 9.0.4 disk, which has
   Apple's OpenGLLibrary in Extensions. Our library has the same fragment
   name, so Apple's file has to leave the Extensions folder. Extensions
   Manager in the guest can do that instead. Apple's other OpenGL files
   and QuickDraw 3D stay. Then set `rave true` and/or `opengl true`, and
   boot.

   Mac OS 8.6 has no OpenGL of its own, and our library works there
   alone. Apple's OpenGL 1.0, from the 8.6 CD's Macintosh SW folder, also
   installs; move its OpenGLLibrary out in the same way. Programs that
   also import Apple's OpenGLMemory, such as the Quake III demo
   (`glmGetInteger`), need OpenGL 1.0 installed for it. Its
   OpenGLUtility (GLU) works with our library, as 9.0.4's does. GLU
   needs a library and an emulator from the same commit: it calls
   through the record that `glc_cc` points to (PLAN.md, "RAVE, OpenGL
   and the JIT").

   On Mac OS 9.2.2 the same block works on a Mac OS Standard disk: it
   was run on a copy of the disk installed as in step 1 (2026-12-22,
   macOS). "SheepRazor GL Test" then draws its triangle, and `RAVE_LOG`
   shows the engine registered (`plug-in loaded ... QARegisterEngine
   returned 0`). No game has been run with RAVE or OpenGL on 9.1 to
   9.2.2 yet.

   For a Mac OS Extended (HFS+) disk, carry the files in on a second,
   small HFS image (checked on a 9.2.2 disk, 2026-12-22):

   ```
   mkfile -n 20m transfer.hfv
   hformat -l Transfer transfer.hfv
   hcopy -m "SheepRazor RAVE.bin" :
   hcopy -m "SheepRazor OpenGL.bin" :
   humount
   ```

   Add it as a second `disk` line. In the guest, drag the files from the
   Transfer disk onto the System Folder icon; the Finder offers to put
   them into Extensions. Drag Apple's OpenGLLibrary out of the Extensions
   folder, then restart the guest. The shared folder with StuffIt
   Expander is another route, still untried.

   Never run `hmount` on a disk image an emulator has open.
5. **Shared folder:** none unless the prefs name one: add
   `extfs /path/to/folder` (since 2026-12-25 there is no default; before,
   it was the host's root). In seamless mode the guest desktop is hidden.
   Use Ctrl-F2 to reach the shared-folder volume, or make an alias to it.
6. **Game controllers:** with the guest shut down, as in step 4:

   ```
   hmount disk.hfv
   hcopy -m "SheepRazor Gamepad.bin" ":System Folder:Extensions:"
   humount
   ```

   It needs Apple's InputSprocket Extension, which 9.0.4 and 9.2.2
   install, and `gamepad true`. On 9.2.2 nothing has been tried beyond a
   start with the driver in place. Only programs that use InputSprocket see controllers.
   The Quake III demo is not one of them: it reads only the mouse through
   InputSprocket.

   Make the driver, and Gamepad Probe if you use it, at the commit the app
   was built from. The emulator refuses those of another layout (see
   Diagnosis).

## Diagnosis

Start by narrowing a fault down:

1. Reproduce it and note how often it happens (for example, 1 boot in 5).
2. Turn one feature off at a time: `jit false`, `ravegpu false`,
   `rave false`, `opengl false`, `gfxaccel false`, window mode instead of
   seamless.
3. Try a fresh copy of a clean disk, and if possible upstream SheepShaver,
   to tell this fork's faults from upstream ones.
4. Check PLAN.md's "Open faults". What was found about older faults is in
   the full log: `git show 527f7d1e:PLAN.md`.

Capture standard error each time: run the binary directly, or use
`open --stderr FILE --stdout FILE`. The logging environment variables below
take a file path.

### JIT

- The AArch64 JIT (AArch64 hosts) and the dyngen JIT (x86 hosts) run unless
  `jit false`, the default in every build that has one. A build without a
  JIT runs the interpreter. The switches below are the AArch64 JIT's
  unless they name the dyngen JIT. If a fault goes away with `jit false`,
  suspect the JIT (or timing).
- `SS_JIT_STATS=1`: compile and flush counts every 5 seconds, and the
  guest PCs where the dispatcher found no block (`PPC-JIT-A64-MISS`
  lines), with the instruction at each. It costs a little on every return
  to the dispatcher, so leave it off when timing.
- `SS_JIT_SELFTEST=1`: runs the self-modifying-code tests at start and
  exits. Exit status 0 means they passed; it needs `jit true`, and exits 1
  without it.
- `SS_ALTIVEC_SELFTEST=1`: runs AltiVec operations at start, each with
  distinct registers and then with its destination shared with a source,
  and exits. Exit status 0 means every pair stored the same result. With
  `jit true` each runs interpreted, then compiled (operations the JIT
  leaves to the interpreter run interpreted both times); with `jit false`,
  interpreted only.
- `SS_JIT_DENY=...`: opcodes left to the interpreter. `all` compiles
  nothing. Otherwise give a comma list: `63` is a primary opcode, `31.266`
  a primary opcode with its extended opcode. For AltiVec (4) the extended
  opcode is the low 11 bits, Rc included (`4.1734` is vcmpgtfp.), or a
  VA form's low 6 (`4.46` is vmaddfp). Bisect with it to find a
  miscompiled instruction.
- `SS_JIT_SHORT_CR=0`: the code of before 2026-12-25, word for word: a
  compare (cmp, cmpl, cmpi, cmpli) and a record form's CR0 build their CR
  field in 14 to 18 instructions after the compare instead of 9. Try it
  when a fault goes away with `SS_JIT_DENY=10,11,31.0,31.32`.
- `SS_JIT_CR_BIT_TEST=0`: the code of before 2026-12-26, word for word:
  a conditional branch on a CR bit (bc, and bclr without a CTR test)
  loads the CR word and shifts the bit down before testing it, instead of
  one TBZ, TBNZ or TST on the word, which a compare or a CR0 build just
  before leaves in a register. Try it when a fault goes away with
  `SS_JIT_DENY=16,19.16`.
- `SS_DISABLE_JIT_CHAIN=1`: no direct jumps between blocks. It turns the
  jump cache and the chained branches back off too.
- `SS_JIT_JUMP_CACHE=0`: blr and bctr always return to the dispatcher,
  instead of going on in the target's block when it is compiled.
- `SS_JIT_CHAIN_BACK=0`: branches back (loops) always return to the
  dispatcher, instead of testing for interrupts and going on.
- `SS_JIT_FULL_FLUSH=1`: flush the whole code cache on any code change, as
  before per-block invalidation.
- `SS_JIT_REGCACHE_BC=0`: the code of before 2026-12-25, word for word: a
  block that ends in a conditional branch (bc, bdnz and their kin) keeps
  every guest register in memory, instead of in host registers until the
  block's exits. Try it when a fault goes away with `SS_JIT_DENY=16`.
- `SS_JIT_STORE_CHECK=0`: stop catching guest stores over compiled code.
  Programs that write code without flushing caches, such as Quake III,
  need the check.
- `SS_JIT_ICACHE_GRANULES=0`: after more than 256 writes into the code
  cache between two syncs (a drop of a few hundred blocks, a full
  flush), invalidate the instruction cache over the whole cache, 64 MB,
  as before 2026-12-26, instead of over the 128-byte granules written.
  The whole cache took 11 to 13 ms on a Mac and 7 to 9 ms on the Pi,
  with interrupts waiting meanwhile. `SS_JIT_STATS=1` counts such syncs
  and the KB they invalidated.
- `SS_JIT_ICACHE_BATCH=0`: each range or run of granules written gets a
  call of its own, with its own barriers, as before 2026-12-26, instead
  of all of them under one set (`a64-jit-icache.h`). On Linux the
  clean and invalidate passes follow what `CTR_EL0` says the host needs;
  macOS does what its `sys_icache_invalidate` does, and a sync of the
  whole cache (`SS_JIT_ICACHE_GRANULES=0`) is one call of it, which is
  faster there. `tests/jit/run.sh icache` checks both ways on the host.
- `SS_NESTED_BLOCKS=0` (AArch64 hosts, with or without the JIT): nested
  runs (interrupt handlers, `Execute68k`, callbacks into the guest) are
  interpreted one instruction at a time, as before 2026-12-21, instead of
  using the block cache and compiled code. Try it when a fault appears
  only while interrupts or sound are busy.
- `SS_JIT_CHECK=1`: checks the JIT's own tables as it runs, and reports
  failures as `PPC-JIT-A64-CHECK` lines.
- `SS_JIT_DUMP=FILE`: writes every compiled block (guest address and host
  code) to FILE.
- The checker build (`-DPPC_A64_JIT_VERIFY=1`) runs each block on the
  interpreter first and compares the result with the compiled code.
  Differences go to standard error. It turns chaining off.
- `tests/jit/run.sh` tests the AArch64 JIT without an emulator, ROM or
  disk.
  - `run.sh encode` (any host): the instruction words of `a64-encode.h`
    against an assembler's. Exit 0 when all match.
  - `run.sh emit` (AArch64 hosts): a digest of the code emitted for a
    fixed set of blocks, in each JIT setting. Save it before a change
    that should leave the emitted code alone and compare after
    (`run.sh emit | cmp before.txt -`); a line that differs names the
    opcode. `run.sh words GROUP` prints that group's words.
  - `run.sh written` (any host): what the instruction-cache sync
    invalidates after writes into the code cache (`a64-jit-written.h`).
    Exit 0 when all pass.
  - `run.sh icache` (AArch64 hosts): code rewritten in place in a code
    cache runs as written after the sync, each way the JIT makes it
    (`a64-jit-icache.h`). Exit 0 when all pass.
  - `tests/jit/dumpcmp.py A B` compares two `SS_JIT_DUMP` files, host
    addresses apart.
- The JIT's sources are `a64-jit*.cpp` in `kpx_cpu/src/cpu/jit/aarch64`;
  `a64-jit-internal.h` lists them and says which uses which. A new
  instruction is an emitter in its family's file and a row in
  `a64-jit.cpp`'s tables.
- lswx and stswx always go to the interpreter. icbi gathers a run of
  lines, compiled or not, and isync invalidates them; isync returns to
  the dispatcher only when there are lines to invalidate.
- FP arithmetic in the AArch64 JIT leaves the FPSCR as the interpreter
  does. A result that is not a normal number inside its precision's
  range (a denormal, an infinity, a NaN, a single at the edge of the
  single range or halfway between two singles), and every result while
  OE or UE is set, goes to the interpreter's handler. A zero result,
  exact or not, is finished in the operation's stub: FPRF says a zero
  of the result's sign, and the record and the store are the ones a
  normal result gets. `SS_JIT_FP_ZERO=0` sends zeros to the
  interpreter too, as before 2026-12-27. Compare with it when FP code
  gives a wrong result.
- An FP arithmetic instruction straight after another in a block takes
  an operand that is the other's result from the host register that
  holds it, instead of loading it from the guest's FPR in memory (the
  result is still stored there). `SS_JIT_FP_FORWARD=0` loads every
  operand, as before 2026-12-27; compare with it when FP code gives a
  wrong result.
- On 64-bit Windows the dyngen JIT's code reaches the emulator's code and
  data relative to rip, and guest memory with a 32-bit displacement. The
  executable keeps ASLR; the code cache and the JIT's data are placed
  within 1 GB of it, and guest memory below 2 GB. The cache is W^X: only
  the pages being written are writable, and those are not executable
  meanwhile. `SS_JIT_WX=0` leaves it writable and executable.
  `SS_JIT_STATS=1` prints where the cache and the executable are.
- The dyngen JIT (x86 hosts) reads `SS_JIT_DENY` too, which also takes
  `none`, and entries starting with `-`, compiled even when an earlier
  entry denies them: `all,-14` compiles addi only. The default is `none`
  on every host. Until 2026-12-22 the 64-bit Windows default left FP
  arithmetic to the interpreter (59 and 63 .18, .20, .21, .25, .28 to .31:
  fdiv, fsub, fadd, fmul and fmadd and its kin).
- FP arithmetic in the dyngen JIT is compiled by the emulator's own code
  (SSE2; `gen_x86_fp_arith` in `ppc-jit.cpp`), not from the precompiled
  ops: it leaves the FPSCR as the interpreter does, and sends the unusual
  results (a zero, a denormal, an infinity, a NaN, a tie it cannot settle)
  to the interpreter's handler. FPRF is worked out from the result only
  when something reads it, and an operation whose FPSCR record the next
  one in its block replaces before anything can read it writes none.
  `SS_JIT_FP_ELIDE=0` makes every operation write its record.
  `SS_JIT_FP_INLINE=0` goes back to the precompiled ops, which leave
  FPRF, FR, FI and the invalid-operation bits unchanged and are a third to a half
  faster on a loop of nothing but FP arithmetic (in a guest program
  they are level on an Intel CPU and slower on an AMD one); with it, a
  deny list that leaves only part of the FP arithmetic to the interpreter
  makes each of those instructions bring the FPSCR up to date at once,
  which is many times slower. Compare with both when FP code gives a
  wrong result or a program's frame rate drops.
  lfs and its kin go through the interpreter's load when the value is a
  NaN or an infinity, which keeps a signalling NaN signalling.
- On x86-64 the multiply-adds (fmadd and its kin) round once, as
  PowerPC's do, in the interpreter and the dyngen JIT, where the host has
  FMA3: Intel's Core processors from Haswell (2013) on and AMD's from
  Piledriver (2012) on, but not every low-power one (Atom, many Pentiums
  and Celerons, AMD's Jaguar). On a host without it, Rosetta 2 and the
  Intel Macs before Haswell among them, they round the product, then the
  sum, as every x86 host did before 2026-12-27, and the instruction tests
  name the host `OS-x86_64-twice`: the C library's `fma()` made the
  JIT's fmadd 27 times slower under Rosetta 2. `SS_FMADD=libm` rounds
  once with `fma()` all the same, in the interpreter's handler, which the
  JIT then leaves them to (on 64-bit Windows the instruction tests found
  24 rows with it one unit in the last place off, 2026-12-27: there the
  default is the one to trust); `SS_FMADD=twice` rounds twice on a host with
  FMA3. Compare with both when a multiply-add gives a wrong result.
  32-bit x86 rounds twice (on the x87), and so do the precompiled ops of
  `SS_JIT_FP_INLINE=0`.

### Boot check

`tests/boot/run.sh VM_FOLDER COUNT` starts a guest COUNT times with the
JIT on and COUNT times with it off, waits each time for the Finder,
shuts the guest down and counts what went wrong. Run it after a change
to the CPU, the JIT, memory or start-up code, on every host the change
is built for: the tests that need no guest have all passed while every
boot of one host crashed (the 64-bit Windows JIT, 2026-12-21).

- `VM_FOLDER` holds a `prefs` file naming a ROM and disks that start
  Mac OS and reach the Finder on their own (no installer, no Setup
  Assistant waiting). They are yours and stay out of the tree. The check
  only reads them: it works on a copy of the ROM and a fresh copy of the
  disks for every boot, in a temporary folder it removes at the end.
- A boot passes when the Finder is the current program, the guest's
  clock runs, the screen is not black, the guest shuts down (the power
  key, then Return), and the emulator leaves with status 0 and no fault
  or illegal-instruction line in its output. During the shut-down the
  check keeps asking the test channel about the guest, as a script that
  watches it would: a question that comes while the emulator takes
  itself apart must not end it with a fault. Each boot prints a line;
  each JIT setting, its counts. Exit 0 when all passed. A failed boot's
  output is kept, and the last line says where.
- One known fault is counted apart and does not fail the check: Mac OS
  9.2.2's shut-down stall (PLAN.md, Open faults), a shut-down that has
  not ended when, in the last 30 s of the wait, the Software Update
  Engine is still among the current programs and the guest's clock
  runs. Its line says `KNOWN`, and its output is kept with a record of
  the shut-down (time, ticks and current program).
  `tests/boot/classify.py` holds the rule; `python3 -I
  tests/boot/classify.py --self-test` checks it.
- `--bin PATH` names the emulator, `--jit on|off` one setting, `--port N`
  the test channel's port (default 9977; the check stops if something
  listens there already, and it stops only the emulator it started).
  `--env NAME=VALUE` and `--pref LINE` add to the emulator's environment
  and prefs: `--env SS_JIT_DENY=all`, for one. The top of the script
  lists the rest.
- The guest gets `ether slirp`, whatever the VM's own `ether` line says
  (`--no-ether` leaves it out). The first packet reaches the guest as
  the Finder starts, and the emulator's work in that interrupt used to
  allocate from the system heap, at every start (PLAN.md, Fix wave,
  `fix/linux-fp-start`). The emulator now prints `WARNING: ... at
  interrupt time` when its own interrupt work calls the guest's Memory
  Manager (`Mac_sysalloc`, `Mac_sysfree`), and the check counts that
  line as a fault. It counts `Memory Manager call ... with the 68k at
  level N` too (Diagnosis, Crashes and hangs). `tests/boot/run.sh
  --self-test` checks which lines count, with no guest.
- Nothing shows on the host: on macOS the guest runs in seamless mode
  with its windows held back, on Linux with SDL's offscreen driver, and
  no sound is played. `--show` uses the display and the sound output.
- It needs Python 3 and runs on macOS, Linux, and Windows in an MSYS2
  shell. A boot takes 20 to 40 s.

### Instruction results

`tests/isa/run.sh` runs every guest instruction on fixed and seeded
inputs, and compares a digest of each instruction's results with
`tests/isa/baseline.txt`. It finds changes; it does not say which result
is right. It needs the built app, but no ROM or disk, and opens no window.

- `tests/isa/run.sh check`: exit 0 when every line matches. It runs the
  interpreter, alone and inside a block, and the JIT the same two ways
  where the build has one: the AArch64 JIT, or dyngen on x86. A line that differs prints the inputs and both
  results of its first differing case.
  Before the lines it runs nine sets of short instruction runs, each
  with a count of failures: `lfs+mffs`, `fp-pairs`, `fp-adjusted`
  (FP arithmetic and frsp whose result overflows with OE set or is tiny
  with UE set, against the manual's exponent-adjusted results, among
  them the fmadd family with a zero addend in each rounding mode),
  `fp-fprf` (FPRF and
  the rest of the FPSCR after two FP instructions, as every instruction
  that reads them sees them), `fpscr-moves` (mtfsfi, mtfsf, mtfsb0,
  mtfsb1 and mcrfs against FPSCR and CR values worked out from the
  manual), `pk-switch` (the FPSCR on both sides of an sc or a
  pseudo-kernel trap that switches it, taken by a stand-in for the
  pseudo-kernel), `pk-enables` (an fmul in blocks decoded for OE and UE
  clear, run again after such a switch or an mtfsf sets one of them),
  `fp-chains` (40000 made-up runs of FP instructions, 20000 more
  whose results are mostly zeros of either sign, and 20000 longer ones
  made to leave FP records unread, with FPSCR reads and moves, block
  ends and instructions left to the interpreter between them, compiled
  against interpreted, bit for bit) and `int-chains` (40000
  made-up runs of integer arithmetic, logic, rotates, compares, CR and
  XER moves, and bc and bclr forward on CR bits and CTR: every GPR, the
  CR, XER, CTR, LR and pc, compiled against interpreted). The two chain
  sets are not run without a JIT; `--only int-chains` runs one alone.
  After the lines, `check` runs `fp-chains` twice more, with
  `SS_JIT_DENY` set to `63.21,59.21` (fadd) and to
  `63.18,59.18,63.25,59.25` (fdiv and fmul): a block ends straight
  after FP arithmetic only before an instruction left to the
  interpreter, so what compiled code carries from one FP instruction to
  the next and must drop at a block's start is tested there. It adds
  about 4 s on a Mac. They are left out with `--only`, `--jit off` or
  an `SS_JIT_DENY` of the caller's.
- `tests/isa/run.sh dump INSTRUCTION...`: every case's inputs and
  results. Compare two builds' dumps to see what changed.
- `tests/isa/run.sh record`: rewrites the baseline from the interpreter.
  A commit that changes the baseline says, for each changed line, whether
  it is a fix or a regression, and why.
- `--only GLOBS` limits the instructions, `--legs` the ways of running,
  `--jit on|off` the VM's JIT setting, `--bin` the binary.
- Differences known on one host or way of running go in
  `tests/isa/exceptions.txt`, each with its reason. Never record a second
  baseline.
- `SS_ISA_SHIFT=N` in the environment moves the test code and its memory
  window N × 16 KB up. The baseline must still match: a result that
  depends on where the code runs is a fault.
- Every decode-table entry has rows or a reason in `isa_exclusions` (in
  `isa_test.inc`); a new entry without either fails the check. Loads and
  stores run aligned, misaligned and across a page; the interpreter leg
  also fails if an instruction changes a register or memory it should
  not.
- `python3 -I tests/isa/altivec_fp.py [DUMP]` says which result is right
  for the AltiVec floating-point instructions: it checks every leg's vD,
  CR6 and VSCR against a model written from the AltiVec manual, from a
  saved dump or one it makes with `run.sh`. Exit 0 when all match.
- `python3 -I tests/isa/fp_estimate.py [DUMP]` does the same for fres and
  frsqrte against the 32-bit PowerPC manual: the error bounds, special
  values, FPSCR bits, FPRF and CR1. By itself it checks the interpreter
  leg; give `run.sh`'s options after `--` for more.
- `python3 -I tests/isa/fp_adjusted.py [DUMP]` does the same for the
  scalar FP arithmetic and frsp with FPSCR[OE] or FPSCR[UE] set: a result
  that overflows with OE set, or is tiny with UE set, is the manual's,
  with its exponent adjusted (by 1536, or 192 for single precision), and
  so are the FPSCR bits, FPRF and CR1. With either bit set every engine
  sends these instructions to the interpreter's handler; fres and
  frsqrte, and `SS_JIT_FP_INLINE=0`'s precompiled ops, still leave the
  result unadjusted. `fp_adjusted.py --rows` checks the `fp-adjusted`
  set's own rows in `isa_test.inc` against the same model, with no
  build.
- The interpreter's FP arithmetic and frsp leave out their test of
  FPSCR[OE] and FPSCR[UE] in blocks decoded while both are clear; setting
  either drops those blocks (`fp_enables_set` in `ppc-cpu.cpp` lists every
  FPSCR writer). `SS_FP_FAST=0` keeps the test everywhere; compare with
  it when FP code gives a wrong result with the JIT off. A build with
  `-DPPC_FP_ENABLES_ASSERT=1` (in `OTHER_CFLAGS`, or `CPPFLAGS` with
  configure) checks at every such operation that both are clear, and
  stops with a `PPC_FP_ENABLES_ASSERT` line if not; run the instruction
  tests and the boot check with it after a change to anything that
  writes the FPSCR. In that build `run.sh check` says how often the fast
  handlers ran in each set and in the rows. After 64 drops in one run the
  fast handlers stop for good (standard error says so); the instruction
  tests start that count again at each case, and fail if they stop.
- `python3 -I tests/isa/legs.py [--bin PATH] [GLOBS]` compares each JIT
  leg with the interpreter's leg on the same host, case by case, for the
  scalar FP arithmetic, loads, stores and moves (or the instructions
  named). `run.sh check` cannot see a difference in a row that an
  exception hides on that host. Exit 0 when no case differs.
- `tests/isa/fp_speed.sh [--bin PATH]` times the bench's scalar FP loop
  with the JIT on and off, and fails when it is under half as fast with
  the JIT on. Run it on x86 hosts after a change to the FPSCR handling,
  the JIT's FP arithmetic or the deny list.
- `tests/fenv/host_fenv_test.cpp` (the build commands are at its top) is
  for 64-bit Windows, where the FPSCR code reads and writes the host's
  FP flags and rounding mode itself (`host_fetestexcept` and its kin in
  `ieeefp.hpp`) instead of through MinGW's slow fenv functions, and for
  AArch64 hosts, where it reads and writes FPSR's flags itself: it checks
  that both give the same. Run it there after a change to them.
- Underneath: `SS_ISA_TEST=check|record|dump` with a prefs-only VM folder,
  and `SS_ISA_FILE`, `SS_ISA_EXCEPTIONS`, `SS_ISA_ONLY`, `SS_ISA_LEGS`.
- Hosts. The baseline is recorded on macOS on Apple silicon.
  - Windows, 32-bit: build as under Windows, then `sh tests/isa/run.sh
    check` in an MSYS2 shell. Its floating point runs on the x87.
  - Windows, 64-bit: the same. Its floating point runs on SSE, and its
    interpreter gives Linux x86-64's results.
  - Linux on x86-64: build as under Linux, then `run.sh check`. The
    dyngen JIT legs run in the default build; one made with
    `--enable-addressing=real` runs only while `vm.mmap_min_addr` is 0.
  - macOS on x86-64: `xcodebuild` as above with `ARCHS=x86_64`, its own
    `-derivedDataPath`, and an x86_64 SDL3 named in `HEADER_SEARCH_PATHS`
    and `OTHER_LDFLAGS`; then `run.sh --bin PATH check`. On Apple silicon
    it runs under Rosetta 2, not on Intel hardware.

- `SS_BENCH_SECS=N` (seconds per item; 0 runs each once, for the checksums),
  `SS_BENCH_ONLY=NAMES` (a comma list of items) and `SS_BENCH_ENG=interp|jit|both`
  (the engines): the ISA bench's settings, in the header of
  `SheepRazor/src/kpx_cpu/isa_bench.inc`. `tests/isa/fp_speed.sh` sets them.

### GPU, RAVE and OpenGL

- `RAVE_LOG=FILE`: a trace of the RAVE engine. Each draw context's line
  says what draws it: the GPU driver (such as `metal`), or "the rasteriser
  here" with the reason (`ravegpu is off`, `no GPU device: ...`,
  `GPU set-up failed: ...`).
- `RAVE_BACKEND=soft`: forces the CPU rasteriser. Compare its picture with
  the GPU's.
- `SDL_GPU_DRIVER=metal|vulkan|direct3d12`: picks SDL's GPU backend.
- `GL_LOG=FILE`: traces every OpenGL call. `GL_LOG_MAX` caps the trace
  (default 200000 lines); after that, only agl calls and call counts are
  logged.
- `GL_EXTENSIONS=...`: replaces the extension string. By default it
  names the 17 extensions of Apple's OpenGL 1.2.4, in Apple's order (the
  table in `gl_query.cpp`; GL_ARB_multitexture only where the GPU draws
  two texture units), then those made since (`more_extensions` there). `GL_EXTENSIONS=""` gives the empty string of
  before 2026-12-23: compare when a program draws wrong, since with the
  names it takes other paths (the Quake III demo draws with two units).
- The names, limits and version are Apple's; what a call does is the
  OpenGL 1.2.1 specification's, also where Apple's software renderer did
  less or otherwise (the owner's decision of 2026-12-23), and the code
  gives the section. Apple's library is matched where the specification
  leaves a choice. Kept different on purpose, in one constant with its
  reason: the depth bits said are Apple's 32 whatever the depth buffer
  is (`DEPTH_BITS_SAID` in `gl_context.h`). Every difference from
  Apple's is listed with its reason in
  `tests/opengl/oracle_exceptions.txt` and
  `tests/opengl/apple/*.known.txt`. `test_spec_core` (in
  `tests/opengl/run.sh`) checks the specification's behaviour and
  errors call by call.
- Auxiliary buffers: every context has four (GL_AUX0 to GL_AUX3), as
  Apple's has. `AGL_AUX_BUFFERS` up to 4 in aglChoosePixelFormat matches,
  more matches no format, and aglDescribePixelFormat and GL_AUX_BUFFERS
  say 4 whatever was asked for. Each is a colour buffer of the
  drawable's size that shares the context's depth and stencil buffers.
  It is made on the GPU when glDrawBuffer or glReadBuffer first names
  it, black with alpha 0, and made again, empty, when the drawable
  changes size. One costs 8 bytes a pixel (the colour texture, and the
  buffer its picture is read back into): 2.5 MB at 640 by 480. A
  context that names none makes none. `GL_LOG` has a line `auxiliary
  buffer N made: W x H` under the call that named it. When the GPU
  cannot make one, standard error says `not done yet: an auxiliary
  buffer the GPU could not make`, and that name then stands for the back
  buffer. A swap never shows one: copy it to the
  back buffer with glCopyPixels.
- `GL_SWAP_WAIT=1`: every aglSwapBuffers waits for the picture and puts
  it into the window before returning. By default a swap returns before
  the picture is read back, and the picture goes in at the program's next
  call or at a VBL, into the pixels nothing drew on since the swap. A
  context whose window was drawn on in between waits until its window
  stays unchanged for 30 swaps and 30 VBLs. Try it when a window shows a
  stale or overdrawn frame. `GL_LOG` counts the swaps by route, and
  standard error says when a context's swaps first start to wait.
- `SS_GL_READ=copy`: a swap's picture is copied out of the GPU's
  read-back buffer before it is written into the guest frame, as before;
  by default it is written from that buffer. Compare when a window shows a
  wrong picture.
- The GPU pipelines of the states most programs draw first (21 of them:
  OpenGL's and RAVE's usual depth tests and blends, glDrawPixels and
  glBitmap, the stencil states) are made ahead, on a low-priority thread
  of their own ("GPU pipelines"), when the GPU device is made: at a
  program's first OpenGL or RAVE use, not at the guest's start. A first
  draw in one of those states then finds its pipeline made, instead of
  waiting 10 to 60 ms for the driver to compile it on a cold cache; a
  draw that comes first waits for the pipeline the thread is making, or
  makes it itself, and is no worse off. At exit the thread starts no
  more and is waited for, at most a second. `GL_PREWARM=0` (it covers
  RAVE too) makes each pipeline at its
  first draw, as before; `GL_PREWARM=log` writes to standard error each
  pipeline made ahead or by its draw, with the time it took, and the
  totals (`GL_PREWARM=0,log` the same with the thread off). Compare with
  `GL_PREWARM=0` when a first frame draws wrong. A pipeline the thread
  fails to make is logged and made again at its draw.
- If a guest program reports that OpenGL is missing, check four things: is
  `opengl` on, is our library in Extensions, is Apple's still there, and
  does standard error say anything? `OpenGL: refused the guest's
  OpenGLLibrary` there means the library was made from another list of
  calls than the emulator's (`tools/gl/functions.txt`): make it again
  with `mkgllib.py` at the app's commit.
- Outside the guest: `tools/gpu/gputest` and `tools/gl/gltest` exercise
  the host side alone (`SheepRazor/src/gpu`, which RAVE and OpenGL both
  draw through, and OpenGL on top of it). The build commands are at the
  top of their sources. `gputest forbid` checks that the module does
  without a GPU when told to, as `ravegpu false` tells it.
  `GLTEST_LOD_VERBOSE=1` makes gltest print every case of its
  texture-filter reference (base level, filters, borders), with the
  pixel furthest off, not only the cases that fail. On Windows,
  build them in an MSYS2 MinGW shell with `-I` and `-L` of the SDL3
  MinGW package in place of pkg-config, with `SDL3.dll` beside them;
  they run over ssh, on Direct3D 12 and Vulkan. On Linux without a display, run them (and the emulator) with
  `SDL_VIDEO_DRIVER=offscreen`: SDL's GPU API finds no backend with no
  video driver at all. `tests/opengl/run.sh` checks the copy of OpenGL's
  picture into guest pixels against the plain pixel-by-pixel copy, and
  runs the unit tests of the matrices, of primitive assembly and of the
  state machine on a pretend GPU. Its last part, `test_coverage`, lists
  what the state machine answers of OpenGL 1.0 to 1.2 (each call, glGet
  name, capability and pixel format) and compares the list with
  `tests/opengl/coverage.txt`: a changed line is a feature gained or
  lost. Before it, `test_oracle` makes the 13,650 calls of
  `tools/gl/oracle_cases.py` on the state machine and compares each
  answer (the result, the error, the memory written) with what Apple's
  OpenGL 1.2.4 gave in a Mac OS 9.2.2 guest (`oracle_apple.txt`); a
  line that differs must be in `oracle_exceptions.txt` with its reason.
  `python3 tools/gl/mkgloracle.py` makes the same calls into a guest
  program, "SheepRazor GL Oracle", and `mkgloracle.py --read PORT`
  prints its answers through testctl: with our library they include
  the agl calls and glGetString, which the test without a guest leaves
  out. After adding calls to `oracle_cases.py`, run it with Apple's
  library (`opengl false`) and save the lines as `oracle_apple.txt`. Then `test_script` runs the scripts of `tools/gl/scripts`
  (pixel formats, pixel store, textures, buffers; it needs Python 3) and
  compares each call's error and each result with what Apple's OpenGL
  1.2.4 gave (`NAME.txt`); `tests/opengl/apple/NAME.known.txt` lists
  the differences kept, each with its reason (`c NUMBER` a call, `e
  NAME OURS APPLES` every call of a function with those two errors, `r
  NAME` a region, `*` for anything). The measured `NAME.txt` files are
  not in the tree, and nor is `oracle_apple.txt`: `GL_APPLE_DIR=DIR`
  names the folder that holds them, and without a file `run.sh` makes
  the calls and says the comparison was skipped. The last ones kept are
  in git history (`git show bffb5315:tests/opengl/apple/NAME.txt` and
  `bffb5315:tests/opengl/oracle_apple.txt`; the auxiliary buffers'
  `aux.txt` in the commit before the one that removed it,
  `git log --diff-filter=D -- tests/opengl/apple/aux.txt`). `python3
  tools/gl/mkglscript.py make NAME FILE` makes a script into a guest
  program that runs at start-up and waits, and `mkglscript.py read NAME
  PORT` prints its results through testctl: with `opengl false` and
  Apple's library in Extensions, Apple's; `mkglscript.py compare NAME A
  B` compares two such files. `python3 tools/gl/mkglprobe.py` makes "SheepRazor GL Probe", a
  guest program that keeps an OpenGLLibrary's strings, some limits and
  the error after each of a list of OpenGL 1.2 and extension calls, then
  waits; `mkglprobe.py --read PORT` prints them through testctl. With
  `opengl false` and Apple's library in Extensions it shows what Apple's
  renderer answers. `python3 tools/gl/mkglstate.py --suite NAME` makes
  "SheepRazor GL State", which does the same for how a library draws:
  errors, glGet values and the colour of a pixel after each of a list of
  draws (`--suites` lists them: blending and logic ops, texture
  environments, points and lines, and the second texture unit's state
  and draws in `units2` and `units3`); `--read PORT --suite NAME` prints
  one line each, to compare Apple's with ours by `diff`. `gltest bench [FRAMES]` (built with
  `-O3`) times the library's share of a frame; compare two builds made
  with `-falign-functions=64 -falign-loops=64`, as code layout alone
  moves it 3%. `gltest early` draws only the texture environments'
  cases, straight after the context is made, while the combiners'
  shader may still be compiling on its own thread: run it on each GPU
  back end after a change to that. `gltest fill [QUADS] [REPS]` times
  what the GPU takes for a filled pixel (plain, depth-tested, textured,
  blended, and with a combiner, a 3D texture, the colour sum, a logic
  op, the stipple and polygon smoothing), which `gltest bench` does not
  see: run it before and after
  a change to the fragment shader, on a Mac and on a Linux host, whose
  drivers charge most for a larger shader. `gltest first [WAIT_MS]`
  times the first draw in each of nine common states against the same
  draw again, WAIT_MS after the context is made (as a program's own
  start-up would): run it with `GL_PREWARM=log` and `GL_PREWARM=0,log`.
  The driver keeps what it compiled from one run to the next (NVIDIA's
  by the program's name, Mesa's unless `MESA_SHADER_CACHE_DISABLE=true`),
  so run a copy under a new name to see a cold cache.
- `tools/gl/glbench.py` times each OpenGL call inside a guest. `gltest
  bench` times the host library's share of one fixed frame, with no
  emulator, and is the tool for a change inside `gl_*.cpp`; `glbench.py`
  times the whole route of every call (the guest's stub, the jump into
  the emulator, the library, the GPU and the picture's way back) and is
  the tool for a change anywhere on that route, for a new host, and for
  comparing with Apple's library.
  - `glbench.py run --vm FOLDER` (or `--rom` and `--disk`) copies the
    disk, puts "SheepRazor GL Bench" (`tools/gl/mkglbench.py`) in Startup
    Items and a fresh library in Extensions, starts a hidden emulator on
    the copy, reads the results through testctl and removes the copy. A
    run takes about four minutes. `--runs 5` boots five times and keeps
    each case's median and spread. `--jit off`, `--window WxH`, `--only`
    and `--skip` (globs on case names, or `cat:fill` for a category),
    `--env NAME=VALUE` (for `SDL_GPU_DRIVER`) select what runs.
  - The result is a text file named after the platform key
    (`glbench-macos-arm64.txt`; the other keys are `windows-x64`,
    `windows-x86`, `linux-x64`, `linux-arm64`), one line a case: ns for
    one call, vertex, pixel, byte or frame with the empty loop taken off,
    and a flag. `ok` means a check proved the work was done (a pixel read
    back, a value stored); `BAD` that it was not, so the time is of
    something else; `absent` that the library lacks the call; `err=` is
    glGetError after the case.
  - `glbench.py compare A B` lists the cases slower or faster by more
    than the tolerance plus the two files' own spreads; `show A B` prints
    them side by side with the ratio. `glbench.py check` runs and
    compares with `tests/opengl/bench/baseline-KEY.txt`. Record a
    baseline with `run --runs 5 --out` on a quiet host; the commit says
    why it moved.
  - `--library apple` runs the same program on Apple's OpenGLLibrary
    with `opengl false`: the reference for which calls are slow by
    nature and which are slow here.
  - Numbers from two machines compare only as ratios. Take the host's
    bench lock when other tests share the host, and look at the load in
    the file's header before believing a number.
  - Where hfsutils is missing, `glbench.py prepare OUT` on another
    machine makes the disk and `run --prepared --disk OUT` starts it.
  - Draw cases end each timed batch with glFinish and a one-pixel
    glReadPixels, so that the GPU's work is inside the time. A swap case
    times aglSwapBuffers as programs see it; `--env GL_SWAP_WAIT=1`
    times the swap with the picture's way into the window.
  - `python3 tools/gl/mkglbench.py --coverage` (also in
    `tests/tools/run.sh`) fails when a name in `functions.txt` has
    neither a case nor a written reason for none. A new export needs
    its line in `functions.txt` (the library needs that anyway) and one
    `add(...)` line in `tools/gl/glbench_cases.py`: category, name,
    variant, the calls as tuples, and for a draw `finish=True` with a
    `check` and the colour to `expect`. Pick a colour that only a
    library with the feature draws, so that the case reads `BAD` until
    the feature works. Then put the program's new digest in
    `tests/tools/test_glbench.py`. The program imports every name weak,
    so it still runs on an older library, where the case reads
    `absent`.
  - A file holds one configuration. Keep one baseline a platform in
    the tree (JIT on, or off where the host has no JIT); other runs go
    in commit messages and pull request bodies as the few numbers that
    matter.
- `tests/rave/run.sh` runs the RAVE engine with no emulator, ROM or GPU:
  the pixel types, clip regions and the CPU rasteriser alone, then the
  whole engine around a pretend guest, whose results (values the guest
  reads back, and a digest of each scene's pixels) must match
  `tests/rave/engine_baseline.txt`, and its `RAVE_LOG` lines
  `engine_log_baseline.txt`. The digests say what the rasteriser drew
  when they were recorded, not what is right. `run.sh bench` times the
  draw loop; `run.sh record` rewrites the baselines, and the commit that
  does says why each line changed. The top of `test_engine.cpp` says how
  to run the same scenes through the host's GPU.
- Inside the guest: `python3 tools/gl/mkgltest.py` makes "SheepRazor GL
  Test", a program that draws a turning triangle through OpenGLLibrary
  for 20 seconds and quits. Put it in Startup Items with `hcopy -m`; its
  docstring gives the pixels to expect. `mkgltest.py --glu` makes
  "SheepRazor GLU Test", which also calls Apple's OpenGLUtility (GLU) and
  draws a textured sphere; install it only where Apple's OpenGLUtility
  is. `mkgltest.py --aux` makes "SheepRazor GL Aux", which draws into
  the four auxiliary buffers, copies between them and to the back
  buffer, and reads one back; it runs with Apple's OpenGL too. Variants
  check the swaps that do not wait (the docstring gives what each should
  show):
  - `--overlay` paints a black rectangle into its window with QuickDraw
    after each swap; standard error should then say that its swaps wait.
  - `--once` paints the rectangle once, 3 seconds in, and draws on; its
    swaps should wait for a while and then stop waiting.
  - `--stop` ends on a red frame and makes no more calls, so that picture
    goes in at a VBL.
  - `--paint` paints the rectangle once, after its last swap.
  - `--dispose` closes its window after its last swap, and calls the
    library 8 seconds later.
  - `--still` draws one frame and makes no more calls.

  `--swaprect` and `--bufferrect` check AGL_SWAP_RECT and
  AGL_BUFFER_RECT; they show the same with Apple's OpenGL.

- `GLTEST_PICTURES=FOLDER`: `gltest`'s floor tests save what they draw
  there, one PPM file each (`tools/gl/gltest/gltest.cpp`).
- `TEST_RAVEGPU_OFF`: set to any value, the RAVE engine's test build
  (`tests/rave/test_engine.cpp`) draws on the CPU, as `ravegpu false` does.

### Sound on Mac OS 9.1 to 9.2.2

- These systems play through Apple's own built-in output, which drives
  an AWACS sound chip and its DBDMA channel. The emulator provides both
  (`newworld/awacs_dbdma.cpp`, SDL 3 builds) and the registry nodes that
  name them. 9.0.4 and earlier use the emulator's own sound component, as
  before.
- `AWACS_LOG=FILE`: each start and stop of the DMA channel with counts
  so far (commands, buffers, bytes, interrupts, and interrupts whose
  handler came late), each chip register write seen with the volume it
  gives, and totals at exit. A sound that plays shows `run:`, then
  `stop:` with the bytes grown by 176400 a second.
- No `run:` line when a program plays: check the Sound control panel.
  Output should list Built-in, and Main Volume should move. With
  `nosound true` the nodes are left out and the system plays nothing.

### Game controllers

- `GAMEPAD_LOG=FILE`: what InputSprocket asks the driver, each device
  and element made, and each program's needs with the control given to
  each. Driver lines name the program running (`program "..."`).
- Each host controller gets a line with SDL's backend (HIDAPI, MFi,
  virtual or other), vendor, product, path and GUID, then `kept` or
  `dropped`. SDL on macOS can list one controller twice, through HIDAPI
  and through Apple's GameController framework (MFi) with Apple's vendor
  id; such an MFi entry whose name the HIDAPI entry's name contains is
  dropped. `tests/gamepad/run.sh` tests that rule, the driver's other
  rules, and the driver against a stand-in InputSprocket, with no SDL or
  guest. [tests/README.md](tests/README.md) lists every test folder.
- With `testctl` set, `pad attach` adds a virtual controller inside the
  emulator. `pad axis N VALUE` and `pad button N 0|1` move it. A
  separate process's virtual controller is not seen.
- "Gamepad Probe.bin" (from `mkdriver.py`) is a check.
  - Opened by hand, it lists InputSprocket's devices and shows each host
    controller's sticks, triggers and buttons live, as a game would read
    them. A key, File > Quit or the close box quits it. Changes also go
    to `GAMEPAD_LOG`.
  - With `GAMEPAD_PROBE=test` in the emulator's environment, put it in
    Startup Items on a disk copy. At start it attaches a virtual
    controller, runs InputSprocket as a game would, unplugs and replugs
    the controller, and quits. It writes `probe: PASS` or `FAIL` to
    `GAMEPAD_LOG`.
- The driver and the probe are stubs whose data layout must match the
  emulator's. Each carries its layout (`GAMEPAD_STUB_LAYOUT` in
  `gamepad_stub.h`), and the emulator refuses another one without calling the
  guest. It logs `refused the driver` or `refused the probe` to standard
  error and `GAMEPAD_LOG`. A refused driver fails to load, as with
  `gamepad false`; a refused probe quits at once. Rebuild both with
  `mkdriver.py` at the app's commit. `mkdriver.py` reads `gamepad_stub.h`. It stops if the stubs
  change while the layout number stays the same; the fix is to raise
  `GAMEPAD_STUB_LAYOUT` and record the new fingerprint.
- To keep a test emulator off the host's real controllers, start it with
  `SDL_JOYSTICK_HIDAPI=0 SDL_JOYSTICK_IOKIT=0 SDL_JOYSTICK_MFI=0` in its
  environment: SDL then sees only the virtual one.

### Seamless mode and display

- `SEAMLESS_LOG=FILE`: a time-stamped log of seamless mode.
- `SEAMLESS_DEBUG=space,nooverlay`: the testctl `debug` switches, on from
  start-up (a comma list of `noraise`, `nooverlay`, `space` and
  `dragcheck`). With
  `nooverlay` the overlay window is made hidden. With `space` every guest
  window's host window is held back from the first one. Start every
  background test VM with both, so that nothing of it shows on the
  user's screen. Sending the testctl commands after boot is too late:
  the Finder's windows are already up.
  `dragcheck` tests the mask made while the mouse button is held: it is
  brought up to date only where the frame changed, and with this switch
  each call also works it out over the whole frame and counts the pixels
  that differ, in a `seamless dragcheck` line on standard error every 60
  such calls. Late pixels (not yet reported by the frame compare) are
  normal; pixels "missed for 8 calls" should stay at 0. The line also
  gives the most pixels the drag added to the mask.
- `VIDEO_LOG=FILE`: what the guest asks the video driver.
- `CURSOR_LOG=FILE`: each cursor the guest sets, accepted for the host or
  declined and why, and its hot spot. `CURSOR_DUMP=DIR` writes each new
  image given to the host as a BMP. Those are programs' images: keep
  them out of the tree. `hardcursor false` makes QuickDraw draw every
  pointer in window mode; compare the two. PLAN.md, "Hardware cursor",
  lists the cursors seen and why each is accepted or declined.
- `SS_FRAME_STATS=1` (SDL 3 builds): every 5 seconds, a `frame-stats`
  line on standard error. It gives counts a second and milliseconds a
  second for each step of showing a frame, on whichever thread does it:
  - the redraw thread's compares;
  - presents and the parts of the texture upload;
  - OpenGL's read-back, and pictures written into the guest frame;
  - the event pump;
  - in seamless mode, the host window order, the host windows' pixels
    (`hostframe`, which with more than one display holds the compare of
    the other displays) and each host window drawn (`hostwin`).

  It also counts torn compares and pictures never shown, the page
  faults per texture upload, and the bytes of the frame the compares
  looked at (`compared`). PLAN.md, under "Frame presentation", says
  what the steps are; the runs that used it are in the full log
  (`git show 527f7d1e:PLAN.md`).
- In seamless mode at 120 refreshes a second, every second compare
  takes the whole frame; the one between looks only where the frame
  changed within the last second. `SS_COMPARE_COLD=1` compares the whole
  frame every time, as before; `SS_COMPARE_COLD=N` every Nth time. With
  more than one display, a display after the first that has not changed
  for a second and does not have the host pointer on it is compared at
  every fourth VBL; `SS_EXTRA_COLD=1` compares it at every VBL, as
  before. Try both when a change somewhere new comes up late.
- A host window is drawn again only when a pixel of its own differs from
  what it keeps; the compare's rectangle also takes in pixels of the
  windows beside the one that changed. `SEAMLESS_REDRAW=all` draws every
  window with a pixel in the rectangle, as before. Try it when a host
  window shows a stale picture. With `testctl` set, `seamless pixels`
  counts the pixels the host windows keep that differ from the frame
  where the guest shows them (0 once the guest has stopped drawing), and
  the pixels their textures draw that differ from those kept (0 always).
- On macOS in window mode the GPU draws the frame from the memory the
  guest draws into (or, below Millions, from the 32-bit copy it is
  converted into), with no upload. In seamless mode the frame reaches the
  GPU through two pixel-buffer textures, written in turn. Standard output
  says which at each screen set-up (`Frame upload: ...`), and why not the
  first, or why it fell back to `SDL_LockTexture`.
  `SS_FRAME_TEXTURE=buffers` forces the pixel buffers and
  `SS_FRAME_TEXTURE=lock` `SDL_LockTexture`, the path other hosts take.
  `SS_FRAME_TEXTURE=directcheck` reads back what was drawn from the frame's
  own memory, every 5 seconds, and reports the pixels that differ from the
  frame (`frame-readback` on standard error), where the window shows it one
  to one.
  `SS_FRAME_TEXTURE=check` uses the pixel buffers, converts the whole
  frame again after each upload and, every 5 seconds, reports on standard error the pixels of the pixel
  buffer that differ from it. "Stale" pixels changed after the last
  compare; `SDL_LockTexture` shows them late too. "Wrong" pixels also
  differ from what `SDL_LockTexture` would show, and should never appear.
  Presents during which OpenGL or RAVE wrote into the frame are left out.
  In window mode it also reads back what was drawn, every 5 seconds, and
  compares that with the frame, where the window shows it one to one.
- On macOS in window mode a frame shown through a gamma ramp is still
  drawn from its own memory: the draw's shader applies the ramp.
  `SS_FRAME_GAMMA=cpu` copies such a frame through the ramp at every
  present instead, as before 2026-12-22; compare the two when a fade
  looks wrong. Check with `SS_FRAME_TEXTURE=directcheck`, whose read-back
  compares one to one, or with `scale_nearest true` when the display
  draws a whole number of pixels for each of the frame's; otherwise its
  line gives only the drawn mean, to set beside the copy's.
  `SS_WINDOW_DENSITY=1` (for tests) makes the window one pixel to a point
  on a display of more, so that the read-back is one to one.
- The copy of a large rectangle (128,000 pixels or more) into texture
  memory, and OpenGL's write of a picture into the guest frame, are done
  in bands by several threads, the emulation thread among them, and
  finish before the call returns. The pixels are the same. The helper
  threads ("Row bands") are made at the first such copy and sleep between
  copies. Threads by the host's logical processors: 4 on eight or more, 2
  on four to seven, 1 (no helpers) below four. `SS_ROW_THREADS=N` (1 to
  8) sets the number, and 1 turns the helpers off. Compare with 1 when a
  picture is wrong, and time it with `SS_FRAME_STATS=1` (`upcopy`,
  `framewrite`).
- 256 colours (and fewer) and Thousands are made 32-bit by
  `frame_convert.h`, not by `SDL_BlitSurface`. `SS_FRAME_CONVERT=sdl`
  goes back to `SDL_BlitSurface`; `SS_FRAME_CONVERT=check` runs both and,
  every 5 seconds, reports on standard error the pixels that differ,
  which should be 0. `tests/frame/run.sh` checks the same without a guest.
  It also tests, with no guest, the frame compare, the gamma ramp's table
  and the copy into texture memory (`frame_compare.h`, `gamma_ramp.h`,
  `frame_upload.h`).
- In window mode the frame is checked for changes 4 ms after each VBL's
  present, so a picture the guest draws just after its VBL is shown at the
  next one. `SS_FRAME_WAKE=timer` checks on the redraw thread's own 60 Hz
  timer instead, as before, which drifts against the VBLs. Compare the two
  when pictures go missing or come late in window mode.
- In window mode, each VBL with a change shows the whole frame as it is
  then, and the VBL after the last change shows it once more: a picture
  drawn just after a check is shown one VBL late instead of never, and
  where it went if it moved. `SS_PRESENT_REPEAT=1` keeps only the showing
  once more; `SS_PRESENT_REPEAT=0` turns both off, to compare when
  pictures go missing or the emulation thread is short of time.
- Gamma ramps (fades). Standard output says `Gamma: the guest set a ramp
  of its own` the first time a ramp changes the picture. With `testctl`
  set:
  - `gamma` gives the video driver's ramp and what the host puts the
    screen through (`shown off` while that is nothing);
  - `gamma test R G B` scales the ramp to those percentages with no guest
    program (`0 0 0` is a fade to black, `100 100 100` ends it);
  - `shot` saves the screen as the host shows it, and `shot raw PATH` as
    the guest wrote it;
  - `seamless colours` gives the mean and greatest colour of each host
    window.

  In window mode, `SS_FRAME_TEXTURE=check`'s read-back line also gives
  the mean and greatest colour of what was drawn. `tools/dsp/mkdsptest.py
  --fadewait 15` makes a DrawSprocket program whose fades last long
  enough to look at. At 256 colours and below the ramp is in the colours
  the driver hands the host (`cscSetEntries`), as it always was: those
  show the guest's whole ramp, Thousands and Millions only what it
  changes from the start-up ramp. `gamma false` turns the handling off.
- Compare against `screen seamless/overlay` and window mode. Ctrl-F2
  shows what the guest itself drew.
- With `testctl` set:
  - `tools/guestwin/guestwin.py --port N` prints the guest's window tree;
  - `tools/guestwin/hostcheck.py --port N` checks the host windows against
    it (exit 0 means they match). On Windows add `--hostlist` with
    `tools/guestwin/winlist.ps1` (the command is at the top of that file),
    run in the desktop session that shows the emulator. On a guest whose
    host windows are held back (started with `SEAMLESS_DEBUG=space`, or
    in desktop mode) the window server lists none of them: hostcheck then
    compares the guest's windows with the host windows the emulator keeps
    (`seamless windows`: guest window, display, place, size and `shown`,
    `held` or `new`, front to back), and fails if a held one is on the
    screen. So a hidden run checks what the emulator makes of the guest's
    windows, and only a visible run what the host does with them;
  - the testctl `shot PATH` command saves the guest screen.
- `tests/seamless/run.sh` runs the unit tests.
- `tools/sdlcap` checks which SDL3 window features a new host supports.

### NewWorld pseudo-kernel

For the ROMs of Mac OS 9.1 and later (PLAN.md, "NewWorld ROMs and Mac OS
9.2.2"); idle with any other ROM.

- `PK_LOG=FILE`: a trace of every KCall and `sc`. It is heavy: the guest
  runs slower and the host busier with it. An `MPExitCriticalRegion` that
  is refused (the caller's key is not the one the region was entered
  with) writes a `refused` line however long the trace is.
- `PK_STATS=1`: every 5 seconds, a `pk-stats` line on standard error:
  how many of blue's refused waits were answered at once and how many
  slept, what ended the sleeps (a host interrupt, a watched object, the
  time, an interrupt posted for the emulator), the host interrupt flags
  taken by kind, how long the emulation thread slept, how many sleeps
  ended at once (the interrupt came while blue ran), and the tasks
  waiting. It also checks the wait table;
  `check ok` should end every line, and a `PK-CHECK` line names a task
  that waits on an object that has something for it.
- MP tasks and blue (the task Mac OS and its programs run in) share the
  CPU in slices: 10 ms for the default weight of 100, a task's own
  weight (MPSetTaskWeight) in proportion. `SS_PK_SLICE_MS=N` sets the
  slice in milliseconds (1 to 1000). `SS_PK_PREEMPT=0` turns the slices
  off, as before 2026-12-22: a task then runs until it waits or yields,
  and blue until it sleeps. Compare with it when sound, the pointer or a
  program that uses Multiprocessing Services misbehaves on these systems.
  With `PK_STATS=1` a second line, `pk-stats: slices of ...`, appears
  while there were any: tasks switched out for blue and at their slice's
  end, blue switched out, blue kept past its slice's end (interrupts
  masked or pending, or inside a native routine), and the host alarms set.
  `PK_LOG` has a `slice:` line for each switch.
- `python3 tools/mp/mkmptest.py` makes "MP Probe", a guest program that
  starts MP tasks that compute and times them against its main task;
  `tools/mp/mpread.py --port N` reads its results over `testctl`. Put it
  in Startup Items with `hcopy -m`. `--spin` makes the main task never
  yield, and `--weights W,W` gives the tasks weights. The docstring says
  what each run should show.
- `python3 tools/vec/mkvectest.py` makes "SheepRazor Vector Test", a
  guest program that keeps a value in each of v0 to v19 and looks at
  them for 5 seconds while a Time Manager task of its own writes other
  values into them at interrupt time, every millisecond. Put it in
  Startup Items of a disk copy; `python3 tools/vec/vecread.py --port N`
  (the testctl port) waits for it and exits 0 when no register was seen
  to change. The pseudo-kernel keeps the vector registers, VSCR, VRSAVE
  and FPSCR of each native context an interrupt ends (`PkKeptVectors`);
  run this after a change to its context switches. On an HFS+ disk,
  which hfsutils cannot write, macOS can put the file there: attach a
  copy of the image with `hdiutil attach -nobrowse`, write the data
  fork, the resource fork (`FILE/..namedfork/rsrc`) and the type and
  creator (`xattr -wx com.apple.FinderInfo`), and detach.
- processActiveTime, in GetProcessInformation's answer, is the larger of
  the guest's count and the host time of the process's turns, to the
  nearest tick (`pk_active.h`, `newworld/pm_active.cpp`). The guest
  counts whole ticks from one switch to the next, so a process whose
  every turn ends inside one tick stays at 0, and the 9.2.2 installer
  waits for its Engine to pass 0. Standard error says so at start.
  `SS_PM_ACTIVE_HOST=0` leaves the guest's count alone, as before;
  compare with it when a program that reads the value misbehaves.
  `PK_LOG` has `pm-active` lines: where the routine went in, and the
  first 40 values raised. With `PK_STATS=1`, a `pk-stats:
  processActiveTime` line gives the calls answered and the values raised
  since the guest started.
- `tests/newworld/run.sh` tests the pseudo-kernel and the sound hardware
  without a ROM: the wait table and the emulation thread's sleep alone,
  processActiveTime's count and the routine that puts it into the
  answer, the MP services on a clock of the test's own, the DBDMA
  channel and codec registers on command lists, then the MP calls inside
  the emulator (`SS_PK_TEST=1`; `--bin PATH` names the emulator).

### Time Manager

- `tests/timer/run.sh` needs no guest: the Time Manager's rules on a clock
  the test sets, then the host's own time functions and timer thread on
  the real clock, with how late the calls came. Run it on each host after
  a change to `timer.cpp`, `timer_unix.cpp` or `timer_windows.cpp`.
- `python3 tools/timer/mktmtest.py` makes "SheepRazor TM Test", a guest
  program that inserts, primes and removes Time Manager tasks for 20
  seconds, from its loop and from the tasks' own routines. Put it in
  Startup Items with `hcopy -m`, or on a small HFS disk of its own for a
  guest whose disk is Mac OS Extended, and read it with `python3
  tools/timer/tmread.py --port N` (`testctl` set): exit 0 when the counts
  left by `RmvTime`, the calls of the drift-free tasks and the guest's
  ticks a second (59 to 61) are right. The docstrings give the stages.
- The warnings `InsTime(...): Task re-inserted`, `RmvTime(...): Descriptor
  not found` and `PrimeTime(...): Descriptor not found` are on standard
  error. Mac OS 9.2.2 gives the second when it removes a task twice, so
  the count depends on the disk and the JIT: on the 9.2.2 disk tried
  (2026-12-25), 2 a boot with `jit false` and about 21 with `jit true`,
  nearly all from one task that runs before the Finder. Mac OS 9.0.4
  and 8.6 gave none.

### QuickDraw acceleration

- `gfxaccel true` (the default) draws some of Native QuickDraw's
  rectangle work in the emulator: fills and inversions, and copies between
  pixel maps of one depth (8, 16 or 32 bits) in srcCopy, the other Boolean
  modes and transparent. Everything else is QuickDraw's own code:
  clips that are not rectangles, copies that change depth or size, the
  arithmetic modes, 1-bit pixel maps. `gfxaccel false` leaves it all to
  QuickDraw; compare the two when a picture is drawn wrong.
- `python3 tools/qd/mkqdtest.py check` makes "QD Check", a guest program
  that draws once in each mode, depth, clip and overlap. Run it from
  Startup Items with `gfxaccel true` and again with `gfxaccel false`, save
  each run's pixels with `tools/qd/qdread.py --dump`, and compare them
  with `qdread.py --compare`: they must be the same, byte for byte. The
  docstrings give the steps. `mkqdtest.py bench` makes "QD Bench", which
  times the same calls.
- `tests/gfxaccel/run.sh` checks the emulator's fills, inversions and
  copies (`nqd_pixels.h`) against a pixel-by-pixel reference, without a
  guest.
- `SS_NQD_STATS=1`: every 5 seconds, `nqd-stats` lines on standard error:
  for each operation QuickDraw asked the hooks about, with its transfer
  mode and depths, the calls and the pixels of their rectangles, drawn in
  the emulator (`native`) or left to QuickDraw (`guest`), and the time
  spent drawing in the emulator. The comment at the top of `gfxaccel.cpp`
  gives the operation codes and the `why` bits. A `rows` line gives the
  least and greatest row bytes of the pixel maps drawn into and copied
  from, and the longest row drawn, in bytes: the pixel code is tested up
  to 36000 (`tests/gfxaccel`).

### Crashes and hangs

- `SIGSEGV_MACH_FAULT=fast|slow` (macOS): how the fault's address is read
  from a Mach exception. Unset, the code picks the fast way when the address
  matches the signal's (`sigsegv_get_fault_address`, `sigsegv.cpp`).

- macOS crash reports are in `~/Library/Logs/DiagnosticReports`
  (`SheepRazor-*.ips`).
- On macOS the app ignores the window state the system saves
  (`disable_window_restoration`), so a crash or a kill is not followed by a
  "reopen windows?" alert that blocks the next start.
- Windows leaves no report. An exception that nothing answers prints
  `Unanswered exception CODE in thread N` on standard error before the
  process ends: whether it was the emulation thread, the address read or
  written, and the call chain, as offsets into the executable
  (`exe+0x...`). Look them up in the same build's `SheepRazor.exe`:
  `x86_64-w64-mingw32-addr2line -f -C -e SheepRazor.exe OFFSET` with
  the offset added to the image base that `objdump -p` gives
  (`ImageBase`). On 32-bit Windows only the faulting instruction is
  given. `tests/sigsegv/win64_chain_test.cpp` checks the handler under
  compiled code without a guest.
- For a hang, `sample PID 10` shows where the host threads are.
- Guest faults. No program or memory interrupt reaches the guest: the
  emulator either steps over the instruction or stops.
  - Strict mode is for finding them: the emulator ends where the fault
    is, with the guest's registers and the code around the pc on
    standard error, and nothing is stepped over, whatever `ignoresegv`
    and `ignoreillegal` say. It is on in a development build (Xcode's
    Debug configuration; `configure --enable-strict` on Linux and
    Windows; any build with `-DSHEEPRAZOR_STRICT=1`) and off in a
    release build. The prefs item `strict true` or `strict false`
    overrides the build, and `SS_STRICT=1` or `0` in the environment
    overrides both. Standard error says `Strict mode (the build)`, `(the
    prefs)` or `(SS_STRICT)` at start-up when it is on.
  - What ends in strict mode: an illegal instruction, a trap that is
    taken, an `sc` nothing answers; an access to memory that is not
    there; a pseudo-kernel halt; an EMUL_OP or NATIVE_OP with a selector
    nobody knows; a call of the emulator's into the guest's Memory
    Manager at interrupt time (below); and what the emulator otherwise
    repairs by itself (a
    JIT block table entry outside the code cache, SCSIDispatch with an
    illegal selector: `Fault recovered from: ...`). Writes to the ROM
    and to the zero page, and the ROM's known probes of absent
    hardware, are skipped in both modes: they are not faults.
  - How it ends. `Strict mode: stopped at ...`, then: for an illegal
    instruction and the like, the host's call chain and `abort()` (a
    crash report on macOS, a core on Linux; on Windows an illegal
    instruction exception, status 0xC000001D, with the call chain as
    `exe+0x...` offsets on 64-bit); for a memory fault, the fault goes
    back to the system (a crash report with the faulting thread on
    macOS, SIGSEGV and a core on Linux, `Unanswered exception c0000005`
    with its call chain on Windows).
  - Release mode. The first fault at each pc gets one line, at most 8
    lines a second and 256 places of each kind: `Illegal instruction at
    PC, opcode = WORD, lr ..., AREA (ROUTINE), program 'NAME'`, or `Bad
    access skipped at PC, address ..., opcode = ..., lr ...`. The area
    is `ROM+offset`, `RAM`, `low memory` and so on; the routine's name
    comes from its traceback table where it has one. When the emulator
    quits, `Guest faults stepped over: N ..., M places listed above`.
    `SS_FAULT_LOG=1` prints a line for every fault. With the AArch64 JIT
    the pc of a bad access is where the block began.
  - `ignoreillegal false` and `ignoresegv false`, outside strict mode,
    stop at that kind of fault with the same report; an illegal
    instruction then makes the emulator quit by itself, with no core.
  - A load that is stepped over leaves 0 in the general, FP or vector
    register it loads into, on every host, with the JIT on or off
    (`tests/fault` checks it). Until 2026-12-24 an AArch64 host left
    there whatever the host register held. On 64-bit Windows the guest can read and write
    everything from 0 to 0x60000000, so an access between the end of
    the RAM and the ROM does not fault there, in either mode.
  - Stepping over an access means decoding the host instruction that
    made it. On x86 hosts the handler knows the integer moves, of a
    register or of a constant (the dyngen ops' dcbz on macOS x86-64 and
    32-bit Windows; since 2026-12-25), and the SSE
    moves (a guest FP or AltiVec store is a `movsd`, `movups` or
    `movdqa`); a vector load is stepped over on Linux x86-64 only. An
    instruction it does not know prints `SIGSEGV: the access to ADDRESS
    cannot be stepped over`, with the instruction's address and bytes,
    then the guest's pc, registers and code, and the process ends at the
    fault (with a core where the system keeps one). Until 2026-12-23 it
    ended there with nothing said (on macOS x86-64 until 2026-12-25,
    where the report itself faulted), and that is how every guest vector
    store outside guest memory ended the emulator. On AArch64 hosts
    every instruction is stepped over: a load's registers are set to 0
    (a load into one lane of a vector, only that lane), and a base
    register that the instruction writes back (pre- and post-indexed) is
    written. Exclusive, acquire and atomic loads are loads here; a
    compare and swap leaves 0 in the register it compares with, and a
    store exclusive 0 in its status register, so a loop that retries it
    ends. One the skipper does not know (SVE, LD64B, the memory copies,
    LDRAA with write-back) keeps its registers, and is stepped over all
    the same with a line of its own, once for each such instruction:
    `SIGSEGV: the access to ADDRESS was stepped over without decoding
    the host instruction at PC (bytes ...)` (since 2026-12-25; before,
    nothing was said).
    `tests/sigsegv/run.sh` checks the moves and the report on Linux
    x86-64, and the loads and stores on Linux and macOS AArch64, without
    a guest.
  - The AArch64 JIT makes the loads and stores outside the areas it
    tests for in line through helpers in the glue
    (`sheepshaver_jit_safe_load` and its kin). They make the access as
    the interpreter does, so a bad one faults there and is reported,
    stepped over or stopped at like any other. Until 2026-12-24 they
    asked the host first whether the page was mapped (`mincore`) and
    left the access out if not: on Linux, which answers that question,
    a bad access under the JIT was then dropped with nothing said, even
    in strict mode.
  - macOS on x86-64 only: the dyngen JIT's precompiled ops take a guest
    address to the host's as `vm_do_get_real_address` does (`TRANS_RAX`
    and `TRANS_RDX` in `dyngen_precompiled/patch_jit.pl`, which writes
    the `_macos` op files): below 0x3000 to the zero page, the kernel
    data pages at 0x5fffe000 and 0x68ffe000 (8 KB each) to the kernel
    data, everything else into guest memory, where a bad access faults.
    Until 2026-12-25 every address from 0x5fffe000 up went to the kernel
    data page, with no fault and nothing said. After editing the macros,
    run `perl patch_jit.pl` in that folder. The accesses made without
    those macros (lvx, stvx and their kin, compiled in `ppc-jit.cpp`, and
    the ops of lmw, stmw, lwarx, stwcx., dcbz and stfsx) test the address
    first, and send one below 0x3000 or from 0x5fffe000 up to the
    interpreter's handler (`gen_x86_jump_if_vm_moved`). Until 2026-12-26
    they went to the host's address, where one in the zero page faulted
    and was stepped over: Mac OS 9.2.2's BlockMove copied nothing there
    with the JIT. A new access compiled outside the ops needs the test.
  - Boots, the Finder, Graphing Calculator, Kid Pix, the QuickTime Player,
    the Quake III demo and the test programs met no illegal instruction on
    9.0.4 or 9.2.2 (2026-12-22), and one bad access in all (PLAN.md,
    "Open faults", guest faults). A fault line is therefore news: find
    its cause, with strict mode, before living with it.
  - A fault in the guest's Memory Manager (a routine named `__NewPtr`,
    `__NewHandle` or the like, or code just after the fragment that
    exports them), "error type 41" as the Finder starts, or a start that
    loops there: suspect a damaged heap, and emulator code that calls
    the Memory Manager from an interrupt. The emulator's interrupt work
    (`emul_op_irq`) runs between any two guest instructions, so it may
    not allocate or free guest memory; memory of its own in the guest's
    address space comes from `SheepMem`. A call that does is reported:
    `WARNING: CALLER (DETAIL) at interrupt time` when it comes in
    `emul_op_irq`, inside an interrupt the CPU glue took from native code
    or an EmulOp, or while the pseudo-kernel keeps a native context an
    interrupt ended. The boot check fails on that line, and strict mode
    stops at it. `Memory Manager call CALLER ... with the 68k at level N`
    is a call from an EmulOp with the 68k's interrupts masked: an
    interrupt handler, or code that masks them. The ROM's start code,
    which masks them at its Name Registry call and which nothing can
    interrupt there, is left out (PLAN.md, Fix wave): boots of Mac OS
    8.6, 9.0.4 and 9.2.2 print no such line, so one is news, and the
    boot check fails on it; strict mode does not stop at it. An
    interrupt taken in the 68k emulator is not seen (`GuestHeapCall`,
    `macos_util.cpp`).
  - `tests/fault/run.sh` raises each kind without a ROM or guest and
    checks both modes and every override: `SS_ISA_TEST=illegal`, `trap`,
    `load`, `store` or `recovered`, and `SS_PK_TEST=halt`, with a
    prefs-only VM folder (`SS_FAULT_REPEAT=N` repeats the fault,
    `SS_FAULT_ADDR=HEX` moves the access, `SS_FAULT_OP=lfd`, `stvx` and
    so on makes it with another instruction; the names are in
    `fault_test_ops`, `sheepshaver_glue.cpp`). With `SS_ISA_TEST=lowmem`
    it runs the loads and stores that compiled code makes in ways of its
    own (`lowmem_test_ops`) in the guest's low memory, which macOS x86-64
    keeps apart from the host's: each must load and store what it
    should, with no fault, with the JIT on and off. It recognises a build that is
    strict by default. On macOS each strict case may leave a crash
    report in `~/Library/Logs/DiagnosticReports`. `tests/boot/run.sh
    VM_FOLDER COUNT` boots a guest of yours COUNT times with the JIT on
    and off and with both items false, and fails a boot that leaves a
    fault line; `--pref "strict true"` makes a fault end the boot where
    it happens.
- In a debugger, take the backtraces (`bt all`) and detach at once. Do not
  leave the emulator stopped.
- `tests/rompatch/run.sh` runs the ROM patches on made-up ROM images
  (zeros, with only the strings the patches look for) of each ROM type
  and CPU, and compares digests of the patched images with
  `tests/rompatch/digests.txt`. It needs no ROM. Run it after a change
  to `rom_patches.cpp`; `run.sh record` rewrites the digests, and a
  commit that changes them says why.

## Dependencies

Includes point one way: down the layers, from what changes often to what
does not. `tools/deps/layers.json` puts every source file in a module and
every module in a layer, bottom first:

1. types and constants (`*_defs.h`, `sysdeps.h`);
2. interfaces the core owns (`video.h`, `thunks.h` and the other headers
   in `include/`);
3. the core (the CPU, the glue, the ROM patches, the devices);
4. guest-facing services (RAVE, OpenGL, seamless mode, gamepad, the
   pseudo-kernel, gfxaccel, testctl);
5. host back ends (SDL, Unix, macOS, Windows, and the GPU and window
   halves of the services);
6. main.

- `python3 -I tools/deps/depcheck.py`: exit 0 when the tree has no
  violation other than those in `tools/deps/allow.txt` and `externs.txt`.
  It needs Python 3 only, and takes a second. Each new violation prints
  as a `NEW` line with its kind:
  - `upward`: a file includes a file of a higher layer;
  - `include-cpp`: a file includes an implementation file;
  - `file-cycle`, `module-cycle`: a ring of includes;
  - `host-api`: an SDL, Win32 or Mach header below layer 5;
  - `extern`: a global of one module used in another, and `local-decl`: a
    function of another module declared in the .cpp that calls it (both
    found with regular expressions, so approximate);
  - `unmapped`: a source file that no module in `layers.json` takes. Add
    every new source file there.
- The core calls the pseudo-kernel, the NewWorld sound hardware and
  seamless mode through tables it owns (`include/core_hooks.h`), which
  those register at the top of `InitAll`. A new call from the core into a
  service is a new entry there, with a do-nothing function in
  `core_hooks.cpp`, not an include of the service's header.
  `tests/hooks/run.sh` checks that every entry does nothing until it is
  registered and reaches the service after.
- `--headers` also compiles each header alone, with the flags of the Xcode
  build (macOS, with SDL 3 installed): `header-alone` compiles only after
  `sysdeps.h`, `header-broken` not even then.
- `--list modules` prints the numbers per module, `--list arrows` the
  module graph, `--list violations` every violation with its place. The
  comment at the top of `depcheck.py` gives the rest.
- Fix a new violation, do not allow it: turn the include round with an
  interface in a lower layer that the higher one implements or registers
  with. An entry in `allow.txt` needs a reason. When a violation is fixed,
  the check names its entry; remove it (`--strict` fails until you do).
- `tools/deps/REPORT.md` holds the numbers at version 0.3.1 and, for the
  worst violations, the smallest change that removes each.
- `tests/deps/run.sh` tests the checker on small trees, then runs it on
  this one. Run it after adding, moving or renaming a source file.

## Filing a trouble report

For people outside the project. Open an issue where you got the source.
Include:

1. **What happened:**
   - what was expected;
   - how often it happens;
   - the steps from a fresh boot.
2. **The diagnosis so far** (for an agent):
   - every setting toggled, and the result of each;
   - the logs read;
   - what is ruled out;
   - the suspected part.

   Mark guesses as guesses.
3. **The build:**
   - `git rev-parse HEAD` and `git status --short`;
   - any extra build flags;
   - `xcodebuild -version` and `brew list --versions sdl3 gmp mpfr` (or
     the compiler and SDL versions on other hosts).
4. **The host:**
   - macOS:
     - `sw_vers`;
     - `sysctl -n hw.model machdep.cpu.brand_string hw.memsize hw.ncpu`;
     - `system_profiler SPDisplaysDataType`, for GPU, displays,
       resolutions and scaling.

     Do not send `SPHardwareDataType`, which carries the serial number.
   - Windows (PowerShell): `Get-CimInstance` on `Win32_OperatingSystem`
     (Caption, Version), `Win32_ComputerSystem` (Model,
     TotalPhysicalMemory), `Win32_Processor` (Name) and
     `Win32_VideoController` (Name, DriverVersion).
   - Linux:
     - `uname -srm`;
     - `PRETTY_NAME` from `/etc/os-release`;
     - `lscpu`;
     - `free -h`;
     - `cat /proc/device-tree/model` (Raspberry Pi);
     - `echo $XDG_SESSION_TYPE`;
     - `vulkaninfo --summary` or `glxinfo -B`.
   - On every host, the number of displays and how they are arranged.
5. **The guest:**
   - the Mac OS version, from About This Computer;
   - the ROM's kind, size and SHA-256 (`shasum -a 256 ROM`);
   - `ramsize`;
   - the Monitors depth and resolution;
   - the Extensions Manager set, or the list of non-Apple extensions;
   - the program, its version and its own settings (renderer chosen and so
     on).
6. **The prefs file,** with paths and names replaced.
7. **Logs and pictures:**
   - the relevant part of standard error and of any `*_LOG` file;
   - the crash report;
   - screenshots.

   Remove user names and paths from all of them.

Never attach ROM files, disk images, install media, the user's documents,
serial numbers or network addresses.

## Releases

- **Tags:** a release tag, `vX.Y.Z`, marks the commit the app was built
  from. Set the version first, in its own commit: the "Preprocess
  Info.plist" build phase in `SheepShaver_Xcode8.xcodeproj` writes it.
- **Fixed once pushed:** on GitHub, `v*` tags cannot be moved or deleted.
  A published release's files cannot be replaced. Check the zip while the
  release is still a draft.
- **Not every release has every host's file.** 0.3.1 has Windows (x64
  and x86) and Linux (arm64 and x64) files and no macOS one, since
  nothing in it changed the macOS app; 0.3.0 stays the macOS download.
  README's [Download](README.md#download) table names the release that
  holds each host's current file and what that file needs (the Linux
  x64 one: glibc 2.43). Bring it up to date with every release.
- **Release notes list only what changed since the previous tag**
  (`git log vPREV..vNEW`): new features, fixes, changed behaviour and new
  known faults.
  - Do not repeat the feature list, requirements or setup steps. Link
    README's [Getting started](README.md#getting-started) instead, and keep
    that section current.
  - v0.1.0 is the exception: as the first release, its notes carry all of
    these.
- **Integrity:** every release's notes give the SHA-256 of each zip, and
  name the commit that the source archives hold.

## Rules for agents working on this repository

- **Content:**
  - Never add ROMs, Mac OS or disk images, Apple binaries or headers,
    disassembly, or third-party program data. Keep extracted material
    outside the tree.
  - Credit outside sources in COPYRIGHT and README's Origin section.
  - A file changed from upstream gets a "Changed for SheepRazor" line under
    its copyright and an entry in COPYRIGHT.
  - New files say "Part of SheepRazor".
- **Records:** PLAN.md holds the plan: architecture, done, open faults,
  next steps, planned work and decisions. Keep dated entries there to a few
  lines. Measurements and run-by-run detail go in `<details>` blocks in
  pull request bodies, and in commit messages, not in PLAN.md.
- **The user's computer:**
  - While the user is at it, do not post host mouse or keyboard events or
    take focus. Start the emulator in the background (`open -g` on macOS)
    and SDL test programs with `SDL_MAC_BACKGROUND_APP=1`.
  - Send testctl input only to VMs you started. Its pointer commands
    override the host pointer for three seconds.
  - Do not stop emulators you did not start: match processes on the VM
    path, not the app name.
  - Say so before you shut down or restart the user's guest.
  - After test runs, leave no guest dialogs open, and never change the host
    display's resolution.
  - Work on copies of disk images. Never mount or write an image that an
    emulator has open.
  - Ask before installing software.
- **Upstream** (macemu and its forks): nothing goes there (pushes, pull
  requests, issues or comments) until the owner has reviewed it. Text
  meant for upstream names neither this project nor local paths or
  machines.
- **Commits:** no AI attribution trailers (Co-Authored-By, session links).
  Push only when asked.
