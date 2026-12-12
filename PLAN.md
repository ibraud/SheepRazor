# Plan: SheepShaver with seamless windows

Goal: a SheepShaver fork where classic Mac OS windows appear on the host
desktop as individual windows, with no emulator frame and no guest desktop,
in the manner of the Classic environment in early Mac OS X.

Requirements (from the project owner):

- Works on every host platform SheepShaver runs on, not macOS alone.
- Guest windows are not wrapped in host title bars or borders. They keep the
  classic Mac OS decorations the guest draws.
- The functions of those decorations (close, zoom, collapse, drag, grow) map
  to the host's equivalent behaviour, or to a similar built-in behaviour
  where the host has no equivalent.
- Every window has its own backing store, or appears to. A guest-side system
  extension is acceptable to achieve this.
- SDL3 if SDL is used at all.
- Guest target is Mac OS 9.0.4. Mac OS 8.6 and older are later milestones.
- Host order: get it working on macOS first, then expand to Windows, then
  Haiku. Linux follows from the shared SDL3 front end.
- All windows may belong to the one SheepShaver Dock or taskbar entry at
  first. Later, each guest application should appear as its own host
  application owning its windows.

Status (2026-12-07): phase 0 under way. Section 1 findings come from reading
the three source trees on that date.

| Phase 0 item | State |
|---|---|
| Upstream merged with history, GPL-2.0 licence | done |
| macOS arm64 build against SDL3 | done |
| Mac OS 9.0.4 installed and booting from a disk image on macOS | done |
| Scripted control channel (`testctl`) for unattended tests | done |
| Windows build with MinGW and SDL3 | parked at the owner's request until macOS works. State: `SheepShaver.exe` builds with MSYS2 MINGW32 (installed through scoop) and SDL's own SDL3 MinGW package, since MSYS2 no longer ships 32-bit SDL. It starts, but booting the guest there is unverified (a guest did run there on 2026-12-08: see "Host platforms"). Source, build and a test VM are on the test machine. 2026-12-10: the executable is now `SheepRazor.exe`, with seamless mode built in; it booted 9.0.4 there in window and seamless mode, cross-built from the Mac. See "Windows 11 host track". |
| SDL3 window capability check (`tools/sdlcap`) | macOS done: borderless, transparent, shaped, placed, raised without activating, minimised and restored all work with SDL 3.4.22. Restacking below a sibling is not in SDL3 and needs a shim. Click pass-through outside the shape not yet checked. Windows not run. |
| Guest extension toolchain | not started |
| Performance baseline | first figure: guest at 3440 x 1440, 32-bit, no JIT, idle Finder in seamless mode uses about 20% of one core on the development Mac |
| M1 overlay mode on macOS | working; see M1 below |

Known issue: the guest froze once at the first-run Setup Assistant, right
after scripted key events were sent. Not reproduced since; key injection
needs a closer look before tests rely on it.

## 1. Findings that shape the plan

### Base tree

| | cebix/macemu (`0fc600a`) | kanjitalk755/macemu (`cd4d150`) |
|---|---|---|
| SheepShaver on arm64 | none (no arm64 code under `SheepShaver/`) | yes, interpreter only (no JIT) |
| macOS Xcode project | 32-bit only (`ARCHS_STANDARD_32_BIT`, target 10.6) | `x86_64 arm64`, targets 10.7 and 10.13 |
| SDL | 1 or 2 | 2 by default, 3 optional |
| Transparency prior art | none | `VIDEO_CHROMAKEY` mode in `video_sdl3.cpp` |

The development machine is arm64 on macOS 27.2, so cebix's SheepShaver cannot
be built here as it stands. cebix's own README points to kanjitalk755 as the
more current tree. **Decided: fork kanjitalk755/macemu and keep cebix as a second remote.**

### Prior art

- **zydeco/macemu, branch `rootless`** (last commit 2024-03-05). Basilisk II
  only, on SDL2. One transparent, borderless, screen-sized window with a mask
  rebuilt every tick; clicks outside the mask are not sent to the guest.
  - Transparent area = the visible region of the guest's desktop port, which
    is the desktop minus every window. This also hides desktop icons.
  - Opaque additions: menu bar, open menus (from the menu save area), cursor,
    and drag outlines (by patching `PaintRgn` and `DragGrayRgn`).
  - It needs a 68k stub to walk the process list, private Process Manager
    entry offsets, and the Process Manager's `lmem` resource to find the front
    process's saved low memory. These are the parts most tied to System 7.
  - Core is `BasiliskII/src/SDL/video_rootless.cpp` (540 lines), with hooks in
    `video_sdl2.cpp`, `emul_op.cpp`, `video.cpp` and `utils_macosx.mm`.
- **kanjitalk755 `VIDEO_CHROMAKEY`**. Derived from the above but simpler: any
  pixel equal to a key colour is transparent. SDL3 only, off by default. The
  SheepShaver Xcode project does not build `video_sdl3.cpp`, and the code
  calls `ADBGetPosition`, which SheepShaver's `adb.cpp` does not have. It is
  not usable for SheepShaver without porting.
- Neither covers SheepShaver or gives one host window per guest window.

### The hard constraint

Classic Mac OS has no per-window backing store. Every application draws only
the visible parts of its windows into one shared framebuffer. Pixels hidden
behind another guest window do not exist anywhere. Left alone, a host window
could only be a masked view of that framebuffer, with holes wherever another
guest window covers it. Section 2, "Backing store", is how the plan removes
this limit.

Two rules hold even with a backing store, because the guest decides which
window a click lands on from its own positions and stacking:

- A guest window's host position equals its guest position, so the guest
  screen is the size of the host display. Host-initiated moves and resizes
  are forwarded to the guest.
- Guest stacking follows host stacking. Raising a window on the host raises
  it in the guest.

Moving a single guest window to another virtual desktop cannot be made
coherent, because the guest still treats it as on screen.

### Hook points in the existing code

- Frame presentation and input: `BasiliskII/src/SDL/video_sdl2.cpp`, shared by
  SheepShaver. Mouse goes in through `ADBMouseMoved` and `ADBMouseDown`.
- SheepShaver's platform video contract is small: `VideoInit`, `VideoExit`,
  `VideoVBL`, `VideoInstallAccel`, `VideoQuitFullScreen`, `video_mode_change`,
  `video_set_palette`, `video_set_gamma`, `video_set_cursor`,
  `video_can_change_cursor` and `video_set_dirty_area`.
- Per-tick hook: `OP_IRQ` in `SheepRazor/src/emul_op.cpp` runs
  `NATIVE_VIDEO_VBL` 60 times a second.
- Calling the guest: `Execute68kTrap`, `Execute68k`, and `CallMacOS*` with
  `FindLibSymbol` for native InterfaceLib routines.
- Patching the guest: `rsrc_patches.cpp` (resources as they load),
  `PatchNativeResourceManager` (native transition vectors), and the `NATIVE_*`
  thunk table in `thunks.h`.
- The emulator currently knows nothing about the guest Window Manager.

## 2. Design

### Where window geometry comes from

Three options were compared.

1. **Host reads guest memory each tick** (the zydeco approach). No guest code.
   Relies on private Layer Manager and Process Manager layouts that were
   worked out for the 68k systems Basilisk II runs. Whether they hold on
   Mac OS 8.5 to 9.0.4 is unknown; my assumption is that they changed, and
   the spike tests it. Reading at interrupt time can catch a region
   mid-update.
2. **Host-installed trap patches** on the Window Manager routines that change
   geometry or order. Event-driven and runs at safe times. Whether native
   callers in 8.5+ always go through patchable entry points is unverified.
3. **Guest-side agent** (code the host injects into the system heap, run from
   an event-loop hook) that uses public Toolbox calls and reports through a
   new `NATIVE_SEAMLESS_*` thunk. Most robust across OS versions, most work.

**Decision, revised after the phase 1 spike: option 1 for Mac OS 9.0.4.**
The host reads the Window Manager's layer tree directly, for both overlay and
per-window mode. It needs no guest code, and the spike showed it gives every
application's windows, in stacking order, with exact shapes and titles. The
guest extension is kept for the real backing store (layer 2) and for older
guests whose structures differ.

What the spike established on 9.0.4 (tool: `tools/guestwin/guestwin.py`,
sample: `tools/guestwin/fixtures/os904-finder-stickies.json`):

- Low memory `0x0A90` always points at a layer: either the layer holding all
  application layers or the current application's own layer. Following
  parent pointers from it reaches the root. `WindowList` (`0x9D6`) is not
  usable for this; it changes with the running process and usually points
  at a plain window.
- Tree shape: root layer, then a layer of system and floating windows
  (Control Strip), then a layer holding one layer per application, front
  application first. Children run front to back.
- Record offsets: `+0x4A` int16 `0xDEAD` marks a layer; `+0x6C` windowKind
  (layers and some windows both use 8, so it cannot tell them apart);
  `+0x6E` visible; `+0x6F` hilited; `+0x72` structure region handle; `+0x76`
  content region handle; `+0x82` parent (layers); `+0x86` title handle
  (windows); `+0x90` next sibling; `+0x94` first child (layers).
- Regions are ordinary QuickDraw regions and include each window's drop
  shadow. A layer's structure region is the union of its visible children,
  so the root layer's region is the union of all visible windows.
- Menus are not windows: the tree is unchanged while a menu is open.
- `CurApName` (`0x910`) names the running process, not the front one, so it
  cannot be used to find the front application.
- Bringing another application forward moves its layer to the front of the
  application layers; its windows keep their order.
- Hiding an application clears the visible flag of its layer and empties
  its windows' regions. The windows' own visible flags stay set, so the
  layer's flag is the one to test.
- Open menus are found through the handle at low memory `0xB5C`: the first
  word is the offset of the innermost open menu's entry (0 when no menu is
  open), entries are 28 bytes starting at offset 28, and each begins with
  the menu's rectangle.

### Backing store

Two layers. The first guarantees the appearance for every application. The
second makes it real where the application allows it.

**Layer 1: host-side retained pixels (always on).**
The host keeps a full-size pixel buffer for each guest window. The parts
currently visible in the guest are copied in live from the framebuffer. The
parts hidden behind another guest window keep the last pixels seen there.
Each host window is shaped to the window's whole structure region and drawn
from this buffer, so it never has holes.

- With position and stacking kept in sync, hidden parts are normally also
  hidden on the host, so the staleness is not seen in ordinary use.
- It is seen when the host shows whole windows apart from each other:
  Mission Control, Alt-Tab and taskbar thumbnails, minimise animations, and
  during a host-driven drag. There the hidden parts show old content until
  the guest redraws.
- Needs no guest code and works for every application.

**Layer 2: real per-window buffers through a guest extension.**
A system extension (working name "Seamless Enabler") loaded at guest startup:

- gives each window an offscreen pixel buffer and points the window's
  drawing port at it instead of the screen;
- (window geometry itself comes from host reads, not from the extension);
- makes the Window Manager treat every window as unobscured, so applications
  draw their whole content and no update events come from overlap;
- redirects the drawing of window frames into the same buffer;
- takes host requests (move, size, select, collapse, close) through a new
  `NATIVE_SEAMLESS_*` thunk;
- shares each buffer with the host without copying, the way the framebuffer
  is shared today.

The real framebuffer then carries only what is not a window: menus, drag
outlines and software that writes to the screen directly. It becomes the
overlay.

Per-window fallback: if the framebuffer changes inside a redirected window's
area, that application is drawing directly to the screen. The window drops to
layer 1, and the choice is remembered per application.

**How sure this is.** Layer 1 is ordinary engineering. Layer 2 is research. I
know of no existing implementation for classic Mac OS, and it depends on
Window Manager and QuickDraw internals in 9.0.4 that I have not examined.
The expected outcome is that well-behaved applications work and some do not,
which is why layer 1 stays underneath. Phase 1 builds a one-window prototype
before the rest of the design is committed.

The extension is built from source in this repository with a classic Mac OS
toolchain (candidates: Retro68, or MPW run inside the guest); phase 0 picks
one. It is delivered to the guest through the existing host-directory volume
or injected by the emulator at boot, to be decided in phase 1.

### What is opaque and what is not

This is the recipe for overlay mode. In per-window mode the residual overlay
starts fully transparent and uses only steps 3 and 4, since windows are
drawn by their own host windows.

The mask is built in this order.

1. Start fully opaque, then make the desktop port's visible region
   transparent. This removes the desktop pattern and desktop icons without
   needing to recognise either.
2. Add the menu bar rectangle, only while the emulator is the active host
   application. (In M1 the menu bar is part of the overlay; from M2 it is a
   window of its own.)
3. Add open menus, the drag outline and the cursor, each found explicitly as
   zydeco does.
4. Add a generic fallback for drawing nobody announced: areas inside the
   desktop region that the video driver reports as changed while the mouse
   button is down or a menu is open. The exact rule is an M1 design item.

No key colour or special desktop pattern is required, so the user does not
have to configure the guest. A "show guest desktop" toggle is the escape
hatch for software that draws straight to the screen.

### Menu bar and desktop

- The guest menu bar is a host window of its own, shown at the top of the
  screen while a guest window has focus. On macOS it covers the host menu
  bar, as Classic did; notched displays need the guest screen to start below
  the notch. On Windows and Linux it sits at the top edge of the work area.
- The Finder desktop and its icons are hidden in seamless mode. Disks stay
  reachable through Finder windows.

### Decoration functions

The guest draws every title bar and control. Clicks on them go to the guest
unchanged, so each control first does what it always did. The host side then
mirrors or replaces the result:

| Guest control | Guest does | Host mapping |
|---|---|---|
| Close box | Closes the window | Host window is destroyed. A host close request (taskbar, Alt-F4, Mission Control) is forwarded as a close-box click. |
| Collapse box, or double-click on title bar | WindowShade to the title bar | Minimise to the Dock, taskbar or Deskbar instead; restoring from the host expands it. |
| Zoom box | Toggles user and standard size | Guest behaviour kept; the standard size is limited to the host work area so it clears the Dock or taskbar. A host maximise request is forwarded as a zoom. |
| Title bar drag | Outline drag, then `MoveWindow` | Phase A: guest drag as is. Phase B: the host's own interactive move runs, with snapping, and the final position is sent to the guest. |
| Grow box | Outline resize, then `SizeWindow` | Same two phases as drag. |
| Click on an inactive window | `SelectWindow` | Host window is raised and focused; host activation is forwarded as a click or `SelectWindow`. |
| Application switch | Process Manager brings a layer forward | All of that application's host windows are raised together. |
| Host focus leaves the guest | Nothing; the front window still draws as active | Menu bar window hides. Whether to make the guest draw its windows inactive is a phase 1 question. |

Which guest calls exist for the forwarded actions on each OS version, and
whether phase B is achievable without visible glitches, is settled in the
phase 1 spike. Each row has a guest-only fallback if host mapping fails.

### Host architecture

Cross-platform support decides the structure: as little per-platform code as
possible, with SDL carrying the windowing.

- **Core** in `SheepRazor/src/seamless/`, platform-neutral and unit-tested:
  guest window snapshot, QuickDraw region decoding, mask building, diffing,
  and the decoration mapping rules.
- **Front-end interface** between the core and the host: create, destroy,
  shape, place, restack and update a window, and deliver input and window
  requests back. It passes plain data (a snapshot plus shared pixel buffers)
  so that a front end can later live in a separate process. That is what
  per-application Dock and taskbar entries will need.
- **SDL3 front end** for macOS, Windows and Linux: one borderless, shaped
  window per guest window, one for the menu bar, and a transparent overlay.
  SDL2 and SDL1 paths are not extended. The macOS Xcode project builds
  SheepShaver against SDL2 today, so moving it to SDL3 is phase 0 work.
- **Haiku.** Tier 2, on x86-64. The host is your fork of Haiku itself (Mac
  hardware support, hardware-accelerated OpenGL), so SheepShaver has to be
  ported to it: the tree's `SheepRazor/src/BeOS` is the old PowerPC-only
  port and nothing under `SheepRazor/` mentions Haiku. The planned route is
  the Unix build with the SDL3 front end, with a small Interface Kit shim
  where SDL3's Haiku support falls short. Both are unverified until M5.
- **Capabilities needed from SDL3 or a shim**, all unverified until phase 0:
  - borderless windows with per-window shapes and transparency;
  - absolute positioning;
  - input pass-through outside the shape;
  - placing a window directly below a given sibling. I believe SDL offers
    only "raise", so this probably needs a shim on every host; check first;
  - showing a window without activating it;
  - keeping helper windows (menu bar, overlay) out of the taskbar and
    window switcher;
  - minimise and restore;
  - dozens of windows, each with its own renderer, at acceptable speed.
- **Platform shims**, small and only where SDL3 falls short: window levels
  and menu-bar covering on macOS (`utils_macosx.mm` already holds this kind
  of code), taskbar grouping and extended styles on Windows, window-manager
  hints on X11.
- Guest state is captured on the emulation thread and handed to the UI
  thread as an immutable snapshot.
- Everything sits behind `ENABLE_SEAMLESS` and a `screen seamless` pref, in
  new files where possible, so upstream merges stay cheap.

### Host platforms

| Host | Tier | Fork support today | Seamless plan |
|---|---|---|---|
| macOS x86_64, arm64 | 1 | yes | Full. Development starts here. |
| Windows (MinGW, x86) | 1 | yes | Full. Tested on the Windows 11 machine. |
| Haiku x86-64 (your fork) | 2 | none; old BeOS PowerPC port only | Full, after a base port of the emulator. Tested after tier 1. |
| Linux on X11 | 3 | yes; built and booted on AArch64 (Raspberry Pi 5, window mode on X11 under Xvfb, and headless, 2026-12-10; see "Linux arm64") | Expected to work through the SDL3 front end; not tried. |
| Linux on Wayland | 3 | via SDL | Wayland does not let applications place their own windows. Run through XWayland; native support is unverified. |
| Legacy X11 driver (`video_x.cpp`) | none | old non-SDL code | Not targeted. |

Windows notes (2026-12-08, MinGW32 build on the Windows 11 machine).

Building there after a `git checkout`: the files in `src/Windows` that
are symbolic links in the repository come out as one-line text files
and must be replaced by their targets (`make links` does not cover
them all).

JIT and structure layout: the Windows Makefile does not build the JIT's
code templates, it takes `cygwin_precompiled_dyngen/*.hpp`, which have
offsets into `powerpc_block_info` and `powerpc_cpu` built in. The block
links added on 2026-12-07 sat in front of `entry_point`, so translated
code jumped through an empty field to address 0 and the emulator died
at start with `jit true`. The links and the generation counter are now
the last members of their structures. Nothing may be added in front of
existing members of those two structures.

## 3. Milestones

### Phase 0: fork and baseline

- Add remotes `upstream` (kanjitalk755) and `cebix`; merge upstream history
  into this repository with the whole macemu tree, since SheepShaver symlinks
  into `BasiliskII/src`.
- Replace the placeholder `LICENSE` with GPL-2.0. The sources are
  "version 2 or later", so the fork has to be GPL as well.
- Guest media: a network share holds a Mac OS 9.0.4 image, a `Mac OS ROM`
  file and a prepared disk image. They stay on the share and never enter the
  repository.
- macOS arm64: build SheepShaver against SDL3 (new Xcode work), with static
  GMP and MPFR, and boot 9.0.4.
- Windows: build with MinGW and SDL3 and boot 9.0.4 on the Windows 11
  machine, driven over SSH. Seeing the result still needs someone at its
  screen or a screenshot step in the test script.
- Build and test scripts for macOS and Windows, run locally. There is no CI.
- SDL3 capability check: a throwaway program that exercises every item in
  the capability list on macOS and Windows, to fix the list of shims.
- Choose the toolchain for the guest extension and build a do-nothing
  extension that loads in 9.0.4.
- Read the SDL3 video driver end to end, including its `SHEEPSHAVER`
  branches.
- Record a performance baseline. arm64 has no JIT, and seamless mode implies
  a display-sized guest screen.

Exit: unmodified SDL3 builds boot 9.0.4 on macOS and Windows; an empty
extension loads; the shim list is known.

### Phase 1: guest spike on 9.0.4

- Dump the guest window list with structure and visible regions, owning
  process, front process and menu state, with Finder, a 68k application, a
  PowerPC application, a floating palette, a modal dialog and an open menu.
- Test whether Window Manager patches fire for native callers.
- Find the guest calls for the decoration table: collapse and expand, zoom,
  move, size, select, close.
- **Backing store prototype:** redirect one application window to an
  offscreen buffer, make it draw while fully covered, and show it in a host
  window. Try it with the compatibility set in section 4.

- Check whether reading guest structures directly (option 1) works on 9.0.4.

Exit: a go, partial-go or no-go on layer 2 with the reasons written down,
the geometry source for overlay mode, the extension's hook list, and a
confirmed or revised decoration table.

### M1: overlay seamless mode (macOS, Windows)

A stepping stone that proves the screen sizing, input mapping and overlay
that per-window mode reuses.

- Guest screen sized to the host display; resolution follows display changes.
- One transparent borderless window with the mask from section 2;
  click-through outside it.
- Guest cursor shown as the host cursor; absolute mouse mapping.
- Guest menu bar shown while the guest is active; show-desktop toggle.

Exit: Finder, SimpleText and one PowerPC application usable alongside host
applications on macOS and Windows.

State on macOS: working as `screen seamless`. Checked with real host mouse
events: pointer mapping, dragging a guest window, clicks reaching the macOS
desktop through the hidden guest desktop, one cursor at a time. Guest
windows, their shadows, the menu bar, open menus and the Control Strip
show; the guest desktop and its icons do not. Idle load at 3440 x 1440 is
about 20% of one core.

Not done yet: the cursor is the guest's own drawing rather than a host
cursor; no show-desktop toggle; no reaction to display changes; depth
switches untested; the compatibility applications not run. The overlay
takes the host menu bar's place while the emulator is the active
application and drops behind other windows when it is not (inherited from
the existing transparent mode). Unix and Windows makefiles list the new
source file but have not been built with it.

### M2: one host window per guest window, with retained pixels

- The host reads the guest window tree each tick and creates, moves,
  reshapes and destroys borderless windows to match. No host title bar or
  border.
- Backing store layer 1: each host window is whole, drawn from its retained
  buffer.
- Host and guest stacking kept in step in both directions.
- Menu bar window and residual overlay.
- Window titles from the guest, so the taskbar, Alt-Tab and Mission Control
  show real names. All windows belong to the SheepShaver application.

Exit: on macOS and Windows, guest windows are listed individually by the
host's window switcher, interleave with host windows, and never show holes.

State on macOS: first cut working as `screen seamless` (the single overlay
of M1 remains as `screen seamless/overlay`). Code:
`SheepRazor/src/seamless/seamless_host.cpp`. Checked with real host mouse
events on Finder and Stickies: each guest window is its own host window
between other applications' windows; a click on a back window activates
the emulator, the guest raises the window and the host order follows; a
title bar drag shows the guest's outline and the host window moves on
release; covered parts of a window keep their last pixels. The overlay now
carries only the guest menu bar, open menus and drag outlines, and is
hidden while another application is active.

Also in place:
- A window the host raises (a click, or without one: tried with an
  accessibility raise plus activation, which is what the window switcher
  and Mission Control amount to) is found by reading the real host window
  order ten times a second. If the guest has not raised it too within
  three quarters of a second, the guest is asked to, through the event
  filter hook described below; it followed in about 0.9 s in every trial,
  without the guest pointer moving. If the hook is not running, a click on
  a visible part of the window's title bar is used instead. If the guest
  still does not follow (a modal dialog is up), the host window is put
  back.
- Calls into the guest. Seamless mode installs its own routine in the
  guest's event filter vector (low memory `jGNEFilter`, `0x29A`), five
  seconds after the window tree first becomes readable, chained to the
  filter that was there. The routine is one emulator opcode
  (`OP_SEAMLESS_GNE`), so the host gets control inside whichever
  application is fetching an event, which is where Window Manager calls
  are safe. There it learns each application's process serial number
  (`GetCurrentProcess`), keyed by the application's layer, and carries out
  requests: `SetFrontProcess` from any application's context, then
  `SelectWindow` in the owner's. A guest reset clears the hook. This is the
  basis for the rest of M4 (move, size, hide, close on the host's request)
  and for the guest side of M3; only window selection uses it so far.
- Applications that draw their own pointer. Kid Pix draws the stamp under
  the pointer itself, on null events, and calls `WaitNextEvent` with a
  sleep of `0x7FFFFFFF` and no mouse region. Under emulation it was woken
  about three times a second whether or not the pointer moved, so the
  stamp trailed the host pointer by about 0.6 s (the same in an ordinary
  1024x768 window, with `idlewait` on or off, at any audio buffer size and
  with a grabbed mouse: it is not specific to seamless mode). What wakes it
  on real hardware is not known. Seamless mode now puts a routine ahead of
  `WaitNextEvent` (trap table entry for `A860`, emulator opcode
  `OP_SEAMLESS_WNE`) that limits the front application's sleep to 3 ticks,
  and to 1 tick while the pointer has moved in the last quarter second.
  Measured stamp lag after that: about 0.05 s. Ordinary windowed mode does
  not have this yet.
- The event filter and the `WaitNextEvent` routine are installed once
  windows have been on screen for ten seconds (the Finder is up), or after
  two minutes. Installed five seconds after the window tree first became
  readable, during extension loading, the guest crashed in about one boot
  in six (emulator SIGSEGV on a jump to `0x61be647c`, or "Finder has
  unexpectedly quit"). Eight boots since were clean; that is not yet proof.
- The hook runs guest code (`GetCurrentProcess`) once per application
  layer, two seconds after first seeing it, and otherwise only to carry
  out a request.
- Test scripts: pointer commands on the testctl channel take priority over
  the host pointer for three seconds, so a script can drive the guest
  while somebody is using the host.
- Kid Pix needs a sound output selected in the guest (Sound control panel,
  Built-in); a system installed with `nosound` has none and Kid Pix's paint
  program then stops with "Couldn't create a required sound channel".
- Click-through and SDL. With the emulator in front, clicks on other
  applications' windows were sometimes taken by our overlay: the user had
  to click twice to raise a native window, and a drag there started a
  selection in the guest. Cause: SDL manages a window's "ignores mouse
  events" setting itself. On every mouse-moved event it sets it from the
  window's shape (`SDL_SetWindowShape`) at the pointer, and clears it for
  a window without a shape, so our own setting lasted only until the real
  pointer moved. Tests that warp the pointer generate no such events and
  passed throughout; a sweep with posted mouse-moved events showed the
  overlay wrongly taking the mouse for 4.9 s of about 8 s.
  Fix: every window has a shape, the size of the window (`HostShape()`).
  SDL uses the shape twice: its renderer masks what the window shows with
  the shape as it was when the renderer first presented after the shape
  was set, and the mouse handling reads the shape as it is now. A
  one-pixel or all-clear shape therefore made the windows blank.
  Per-window windows: shape = where the window has pixels, set again
  whenever that changes. Overlay: set solid, so that it can show anything
  (drag outlines, menus), left alone for one redraw, then written in
  place with the mask, which only affects clicks. Writing the mask
  before that first redraw lost the drag outlines (reported by the user). Our own per-tick setting stays, for the time between
  mouse-moved events (menu open, button held). After the fix the same
  sweep shows no wrong time, and the scenario's pixel check passes.
  A button press that is not over anything the guest shows is also not
  passed to the guest, whichever window received it.
  Lesson for tests: move the pointer with posted mouse-moved events
  (`glide`), not by warping it.
- Sound hang (not a seamless matter; upstream, arm64). The user played a
  voice in the Speech control panel and the guest's front application
  hung, with the pointer and clock still running. In the hung emulator:
  the audio thread was waiting for the guest to acknowledge an audio
  interrupt, the audio interrupt flag was clear and the semaphore at 0,
  so the request had been lost. `atomic_or/and/add` in `main_unix.cpp`
  rely on a spinlock that exists only where `sysdeps.h` has a
  test-and-set, which excludes arm64; there they compiled to a plain
  load/modify/store (checked in the disassembly), so a flag set by the
  audio thread could be overwritten by the emulation thread clearing
  another. Now compiler atomics. Not reproduced on demand: six plays
  worked on both the old and the new build, as expected of a rare race.
- Guest crashes ("Finder has unexpectedly quit", emulator SIGSEGV at
  pc 61be647c on a guest restart), under investigation 2026-12-07.
  Two defects found by reading, neither yet shown to be the cause:
  (1) calls into the guest from the event filter (GetCurrentProcess,
  SetFrontProcess, SelectWindow) were made with all 68k registers zero,
  so A5 was 0 while SelectWindow drew; they now use the registers the
  filter was called with. (2) The hook delay's two-minute limit went by
  the guest's Ticks, which survive a restart for a while; it is now
  counted on the host and restarts with OP_RESET.
  Tracing added (all to the SEAMLESS_LOG file): guest reset, hook
  install, every call we make into the guest with the application's
  name, the guest's SysError calls (code, registers, stack; trap A9C9
  is patched with the other hooks), and bad guest memory accesses that
  `ignoresegv` skips silently (first 400). The test VM's prefs have
  `ignoresegv true` and `ignoreillegal true`, so a guest fault does not
  stop the emulator; illegal instructions are printed to stderr.
- Finder hang caused by raise forwarding (2026-12-07, from the log). The
  user opened a file the Finder had no application for; the Finder put
  up its "select an alternate program" alert. The new host window came
  up in front on the host before the guest's window list showed it in
  front, which the order check took for a raise made by the host; 0.75 s
  later the hook called SelectWindow on the alert from inside the
  Finder's event loop, and the Finder never fetched another event (busy
  loop, clock and pointer alive). Now a host order change is forwarded
  only within a second of our application being brought forward; while
  it is already active the guest is the one reordering windows. A raise
  made by Mission Control while we are already active is therefore not
  forwarded. Still open: whether SelectWindow from the filter is safe at
  all when a modal window is up; the request should also be refused then.
  One skipped bad access by the Finder (pc 1085aa88, address 00004000)
  was logged just before, as the alert came up; not explained.
- Profile, 2026-12-07 (macOS arm64, Graphing Calculator demo running in
  seamless mode on a 3440x1440 display, `sample` for 10 s). Emulation
  thread: 72% running guest code in the interpreter (44% instruction
  handlers, 23% the dispatch loop in `powerpc_cpu::execute`, 5% floating
  point), 14% idle, 9% per-frame video and seamless work (`VideoVBL`:
  `seamless::Update` 3.5%, `HostFrame` 2.5%), 4.5% `SDL_PumpEvents`
  called on every interrupt. Redraw thread: 13% of a second core
  comparing the whole frame (`update_display_static_bbox`). About 50
  threads, most of them idle work-queue threads.
  Done: events pumped at most every 4 ms; no main-queue block per window
  per tick unless the mouse-ignore setting changes.
  By source line, the dispatch loop's 23% is mostly the per-instruction
  indirect calls (14%); finding the next block was 2.5 to 2.8%.
  Blocks are now linked to the two blocks that last followed them
  (`link[]`, void when `block_generation` changes). Measured with a
  background boot of a 640x480 non-seamless VM on the clean disk, time
  until the Finder is the front application, three alternating runs:
  10.5 s before, 9.5 s after, every time (a benchmark script and
  VM kept outside the repository). More than the profile
  suggested; the marker is coarse, so treat it as "not slower, probably
  some percent faster".
  The larger step for the interpreter would be threaded dispatch: each
  handler jumping to the next one, which removes a call and return per
  instruction and gives each handler its own indirect branch.
  Candidates, largest first: (1) the interpreter: there is no JIT on
  arm64; try an x86_64 build with the JIT under Rosetta and measure, and
  look at chaining cached blocks to cut the dispatch loop; (2) read the
  window tree and rebuild the mask less often than every tick when
  nothing changed; (3) dirty tracking for the redraw thread in place of
  a full-frame compare.
- Shared folder: `extfs <dir>` in prefs; the volume ("Unix") is on the
  guest desktop, which seamless mode hides, so it was added to the
  guest's Favorites (Apple menu > Favorites) with the Finder's
  File > Add To Favorites. A general way to reach desktop items in
  seamless mode is still needed.
- Diagnostics: with `SEAMLESS_LOG=<file>` in the environment the emulator
  logs activation, overlay state, button presses and raises with
  millisecond time stamps. testctl `debug noraise|nooverlay on|off` are
  fault-finding switches.
- Hotkey-F2 (Ctrl-F2 by default) shows the whole guest screen, desktop and
  icons included, in the overlay, and hides it again. Tried through
  testctl (`desktop on|off`) and with a real Ctrl-F2 on the development
  Mac. macOS has a system shortcut on Ctrl-F2 (move focus to the menu
  bar); where that is switched on, the key will need changing.
- Window titles are converted from MacRoman to UTF-8.
- A window resized by the guest keeps its retained pixels, aligned at the
  top left corner.

Not done yet:
- Shapes are not passed to the host for hit testing; clicks are routed by
  switching pass-through on the window under the pointer.
- Pop-ups that are neither windows nor menu-bar menus (the Control Strip's
  module menus) show only while the mouse button is held, through the
  changed-pixel detection. Clicked open and left open, they would not show.

Colour depths: thousands and 256 colours were tried through the Control
Strip; windows, menu bar and pop-ups show correctly and the host windows
still match. Resolution switches are not offered in seamless mode.

Checks that pass on macOS (`tests/seamless/host_scenario.py`, which
compares host windows with guest windows after each step, in position,
size, order and the pixels of the front window): open, switch
application by clicking a back window, move, resize, zoom, collapse,
expand, hide others, show all, close. Also checked by hand with real host
events: typing into a guest window, Cmd-W reaching the guest, a modal
dialog as its own window, and the stacking correction when the guest
refuses a raise. The guest cursor is shown as the host cursor.

The guest screen starts below the top of the display by the difference
between the host and guest menu bar heights (10 rows on the development
Mac), so that both menu bars end on the same row. The owner's decision
(2026-12-07): the guest menu bar overlays the host's, and the rows above it
are filled with black (the user's choice on 2026-12-07; earlier the menu
bar's top edge was stretched up over them); the overlay does
this, and a click in the padding goes to the guest menu bar. macOS will not place an
ordinary window under its menu bar, and without this a guest window near
the top was drawn off its guest position.

### Display changes and more than one display (research, 2026-12-08)

Reported: after the Mac was taken off an external display and used on its
own panel, seamless windows could not be clicked.

**What the code does today.** Everything about the display is read once,
at start: the size of the primary display (the guest screen's size), the
host menu bar's height (`seamless_top`), the refresh rate, and the sizes of
the mask and the overlay. No SDL display event is handled. Two things then
go wrong when the display changes:

- The guest screen keeps the old display's size, so guest windows can sit
  outside the new one.
- Host windows are placed from a fixed origin (the top left of the primary
  display) and a host window is only placed again when the guest moves it.
  When a display goes away the host moves the windows that were on it;
  after that a host window is no longer where the guest has its window,
  and a click on it reaches the guest at a point where there is nothing.

The second point is read from the code (`HostFrame()` in
`seamless_host.cpp`); what macOS did to the windows was not observed. It
fits the report but was not reproduced: there was no log of that run, and
reproducing it means unplugging a display.

**Guest side, tried in a background VM (Mac OS 9.0.4).** The guest can be
given a new screen size while it runs, with no guest software:

- The driver registers a second interrupt service, `'dci '` (connection
  change), beside `'vbl '`. Raising it makes the Display Manager ask the
  driver again within about five ticks: current mode, connection, mode
  timing, video parameters.
- If the connection is the same as before, nothing more happens, even
  when the current mode is no longer offered.
- If the connection reports tagging (flag bit 2) and its tagged data
  differ from last time, the Display Manager lists the resolutions again
  and calls `cscSwitchMode` itself. With one resolution on offer, that is
  the one it takes.
- Sizes tried in a row, each taking 6 to 9 ticks from interrupt to switch:
  1280x960 to 900x700, 1500x1000, 1800x1131, 1000x700, 1700x1100 and back.
  The menu bar, the Control Strip and the desktop follow each time.
- Windows: one left partly outside a smaller screen stays where it is. One
  left wholly outside is brought back far enough to reach its title bar.
- Desktop icons are moved in when the screen shrinks, on top of each
  other, and are not put back when it grows. Seamless mode hides the
  desktop, so this shows only in desktop mode.
- The depth is kept: each switch asked for millions again.
- The new resolution needs an ID the guest is not already in; two custom
  IDs take turns. The mode the guest is in must stay valid, unlisted,
  until it has switched.

Two defects found on the way, both fixed on the branch: the running
driver held a reference into the mode table, which crashed the redraw
thread when the table changed (it now keeps a copy, and the redraw thread
is stopped while the table is rewritten); and listing resolutions looped
for ever when there was none to offer.

Not tried: a size larger than the host display (window mode refuses it),
a guest set to fewer colours than millions, Mac OS 8.6, a change while a menu is open or a
drag is under way, and the same switch with the seamless overlay and host
windows.

The test commands are `vsize W H` and `dci` in testctl; `VIDEO_LOG=file`
logs the driver's calls.

**Host side.** SDL 3.4 turns macOS display changes into events (read from
its source, not yet observed here):

| Change | Events |
|---|---|
| Display unplugged or plugged | `DISPLAY_REMOVED`, `DISPLAY_ADDED` |
| Arrangement changed, or another display made the main one | `DISPLAY_MOVED` |
| Resolution changed, including scaled against native | `DISPLAY_DESKTOP_MODE_CHANGED`, `DISPLAY_CURRENT_MODE_CHANGED` |
| Menu bar or Dock changed the usable area | `DISPLAY_USABLE_BOUNDS_CHANGED` |
| A window's display has another scale factor | `WINDOW_DISPLAY_SCALE_CHANGED`, `WINDOW_PIXEL_SIZE_CHANGED` |

They come in bursts, so the emulator should wait for them to settle
(a few hundred milliseconds) and then compare the layout with the one in
use.

On macOS, SDL positions and sizes are in points, and the guest is drawn
one guest pixel to one point. A change between a scaled and the native
mode is therefore only a change of size; the scale factor matters to the
textures alone. The menu bar's height differs between displays (39 points
on the notched panel), so `seamless_top` has to be read again too.

On Windows, positions are in pixels and each display has its own scale.
One guest pixel to one host pixel is small on a dense display, so a whole
number scale per display is needed there, and a guest window moved between
displays of different scale changes size on the host. Seamless mode has
not been brought up on Windows yet; this is for when it is.

**What a fix needs, whatever the model below.**

1. One function that gives the layout: for each host display its bounds,
   usable bounds, scale and menu bar height, and from those the guest
   screen's size and its origin on the host.
2. Display events, settled, lead to a new layout. If the size differs, the
   guest is switched as above; in any case the overlay is resized and
   every host window is placed again from the new origin.
3. The pointer mapping and the window placement use the same origin.
4. A testctl command that pretends a layout, so that this can be tested
   without touching real displays, and one real unplug test at the end.

**More than one display: three models.**

- **A. One guest screen on one host display.** The guest screen follows
  one display (the main one, or one the user picks). Guest windows cannot
  go to another display. Needs only the steps above.
- **B. One guest screen over all displays.** The guest screen is the
  bounding box of the host displays. Cheap after A, but the guest knows
  nothing of the gaps and seams: the menu bar spans the whole width,
  zoomed windows and centred dialogs straddle displays or land where
  there is no display, and the frame buffer and the cost of comparing it
  grow with the box.
- **C. One guest display per host display.** What Mac OS does natively:
  each display is a device with its own rectangle, windows zoom to the
  display they are on, the menu bar is on one of them. The emulator has
  one video node, one driver instance, one frame buffer and one overlay
  throughout, and the seamless mask assumes one screen; all of that would
  become per display. Displays would have to exist from boot and be
  switched active and inactive, and their arrangement set from the host
  through the Display Manager. None of this has been tried.

Decided (owner, 2026-12-08): A first, on the main line; then C on a branch
of its own, without the RAVE work. B is not wanted. Changed (owner,
2026-12-09): the branches, C and the RAVE work included, are merged into
main.

**Model A as built.** `seamless_read_layout()` in `video_sdl3.cpp` gives
the layout: the primary display's place and size, and the rows its menu
bar is taller than the guest's. `seamless_follow_display()` looks at it
twice a second, and at once after any SDL display event. A layout that
differs has to be seen unchanged three times, a fifth of a second apart,
before it is acted on.

- Another size: the guest is asked to switch (as above). The layout comes
  into use when the guest has switched: the overlay is resized in place,
  and every host window is placed again from the new origin.
- Same size somewhere else: taken into use at once.
- Any display event, even with the layout unchanged: every host window is
  placed again, since the host may have moved them.
- The overlay window is now kept across changes of mode. It used to be
  destroyed and made anew on each, and the old windows stayed in the
  window server's list.
- Display events, layouts and re-placements go to the seamless log.

Tried in the background VM in seamless mode with `layout X Y W H TOP`
in testctl, which stands in for the display (`layout off` goes back to the
real one): smaller, moved without a change of size, a taller menu bar,
back to the real display, and sixteen changes within three seconds
(one switch, to the last). After each, the guest screen had the size
asked for and the host windows were at the guest's positions from the new
origin. One host window was captured after a change and drew correctly.

Colour depth, tried with the `multi-display` build, which has a test call
for it: switching the guest to 256 colours and back keeps the one overlay
window, and a guest at 256 colours stays at 256 through a change of
layout. What the host windows show at 256 colours after a change was not
looked at.

`tests/seamless/host_scenario.py`, run against the background VM, reports
the same before and after this work: window positions and sizes agree at
every step, and the comparison of the front window's pixels fails from
the first step on (also with the build from before). The test was written
on a display at scale 1 with another disk; why the pixels differ here was
not looked into.

Not tried: a real display being unplugged, plugged in or rearranged; a
change while a menu is open, a drag is under way or desktop mode is on (a
change is held back while desktop mode is on); what the overlay shows after
a resize (it is hidden while the emulator is not the active application,
as it was throughout these tests).

First real test (owner, 2026-12-08, external display plugged in while the
guest ran): the guest went from 1800x1150 to 3440x1430, and the log shows
what was assumed: macOS had moved all four host windows (280 rows down),
and they were put back.

Found in that test: a guest window dragged more than half way off the
screen towards the neighbouring display vanished. The host gave the window
to that display (it showed up 33 rows below that display's top in the
log), where only the part beyond the guest screen was, which has no
pixels. A host window is now only the part of the guest window that is on
the guest screen, so it never reaches onto another display. Checked in the
background VM by its frame: 647 wide on screen, 343 wide when dragged past
the right edge, 647 again when dragged back.

A guest window larger than the new screen keeps its size and runs off the
bottom or the right, as on a real Mac.

### Known guest fault on wide screens: the drag highlight stays (2026-12-08)

Owner's report: in the Finder, the highlight a window gets while something
is dragged over it stays when the drag leaves or ends, until the window is
redrawn (collapsing it and back clears it).

It is in the guest's own frame buffer, so the display path shows what the
guest has. Reproduced in the background VM on a copy of the owner's disk,
with test input, and narrowed down:

- It needs a guest screen wider than 2048 pixels (row bytes above 0x2000
  at millions of colours): fine at 2040 by 1100, stuck at 2060 by 1100,
  2600 by 1100, 3200 by 1000 and 3440 by 1430.
- It does not need seamless mode (plain window mode shows it), the guest
  hooks, the accelerated drawing (`gfxaccel false` shows it), or any of
  this branch's changes (the build from before 2026-12-08 shows it).
  Twice the guest memory makes no difference.
- It does need something on the owner's disk: the test disk, with the
  default highlight colour and no desktop picture, clears the highlight at
  3440 by 1430. The owner's disk has an orange highlight colour and a
  desktop picture; which of these (or what else) matters was not found.

So: something in the guest's drawing of that highlight does not work with
row bytes above 0x2000, in a case the test disk does not reach. Not
looked into further.
### One guest display per host display (model C; branch `multi-display`, merged into main 2026-12-09)

Started 2026-12-08. What it stands on was tried first, in the background
VM with Mac OS 9.0.4, and holds:

- **A second display at start.** A second video node in the device tree
  (then prefs item `display2 W/H`, now `displays N`) gives the guest a second device: it starts
  with two displays side by side, the desktop on both, and a window
  dragged across draws on both. One driver serves both nodes; it tells
  them apart by the node at initialisation and by the driver reference
  number after that.
- **Arrangement from the host.** `DMMoveDisplay`, called in the guest
  where an application fetches an event (the seamless event-filter hook),
  moves the second display, also to negative coordinates. The desktop
  region follows.
- **A display going away and coming back.** `DMDisableDisplay` takes the
  device off the desktop (its active flag clears, the desktop region
  shrinks to the other display) and `DMEnableDisplay` puts it back.
  Reporting the connection as not in use through the connection-change
  interrupt does not do this: the Display Manager asks both drivers again
  and leaves the display on.
- **Size.** Not tried on the second display; the first display's way (see
  above) goes through the same driver code.

Test commands: `dm move|disable|enable|main|depth REFNUM [X Y]`, and for
the displays after the first, numbered from 2: `xd list`, `xd N on|off`,
`xd N size W H`, `xd N shot FILE` (its frame buffer as a picture). The
guest hooks are only installed in seamless mode, so `dm` needs
`screen seamless`.

**A display that is there from start but off: not found.** A display has
to have its node when the guest starts, and one with no host display
should then be off the desktop. Nothing the driver reports at start keeps
it off (tried on the second display, Mac OS 9.0.4): the connection flagged
as not in use, with and without the tagging and hot-plugging flags; an
unknown connection type; an error from the connection status call; no
resolutions offered. In every case the guest started with the display on
the desktop at 1024 by 768. So a display without a host display is on
from start until the guest hooks are in (ten seconds or so after the
desktop is up) and is switched off then with `DMDisableDisplay`. Whether
the guest remembers a display as switched off over a restart was not
tried. The other way out, nodes only for the host displays present at
start, would leave a display plugged in later without a guest display
until the guest restarts.

**Step 1 as built** (2026-12-08). Prefs item `displays N` (1 to 4), in
seamless mode only; window and full-screen modes have one display
whatever it says. The displays after the first each have their own mode
table, connection interrupt, hidden previous mode and frame buffer; they
start at 1024 by 768 and still have nothing on the host. The reserved
area for frame buffers grew from 80 MB to 224 MB: 80 for the first
display, 48 for each of the others (3840 by 2160 at 32 bits fits, 5K does
not). It lies between the ROM and the emulator's own data in the guest's
address space, where there are about 250 MB, so this is the limit.

Tried in the background VM: four displays listed by the guest at start;
displays 3 and 4 resized through their own interrupts (to 1600x900 and
800x600; the guest switched, and the picture of display 3's frame buffer
showed the desktop at the new size); displays 2 and 4 disabled and
enabled; display 3 moved to the left of the first. In window mode with
`displays 4` the guest had one display. Not tried: a guest restart with
several displays; depth changes on the others; Mac OS 8.6.

**What is left, in order.**

1. Done, see above. Left of it: switching displays without a host display
   off as soon as the hooks are in (belongs with step 4).
Settled before steps 2 to 4 (2026-12-08), from what was seen so far:

- **A host window per guest window and display.** macOS, with a Space per
  display, gives a window that straddles two displays to one of them
  (that is why host windows are clipped to the guest screen). A guest
  window across two guest displays therefore gets one host window for
  each, cut to that display's rectangle; the pieces of one window are
  stacked together.
- **Guest to host per display, not from one origin.** The Display Manager
  does not put displays just where it is told: moving display 3 shifted
  display 4 as well, and disabling display 2 slid display 3 over. The
  rows above the guest menu bar and the scale differ per host display
  too. So each display's rectangle is read back from the guest after
  every Display Manager call, and a table holds guest rectangle and host
  origin per display.
- **Depths on the displays after the first** (built): at first millions
  of colours only, with no colour table on the host. Since 2026-12-11 they
  offer the first display's six depths, each display with its own colour
  table (see "Display 2 offered only Millions of Colors" in section 3).
- With one display nothing may change: the main device is at 0,0. First
  thing to check after each step, since the everyday VM runs this code.
- Known gap to come: menus and drag outlines on a display other than the
  main one need an overlay there as well.
- The frame comparison for a 4K display every tick has a cost: compare
  enabled displays only, and measure.

(Steps 2 to 5 below are as first planned; see "Steps 2 to 5 as built".)

2. Host video: what is now one of everything becomes one per display: the
   frame buffer copy and comparison, the texture, the redraw. Colour
   tables and the cursor stay with the main display.
3. Seamless core: the mask, the owner map and the changed-pixel detection
   cover the bounding box of the displays, in guest global coordinates,
   which can be negative. A host window takes its pixels from every
   display it touches.
4. Layout: `seamless_read_layout()` returns every host display. The
   guest's displays are sized (connection interrupt), arranged
   (`DMMoveDisplay`), switched on and off (`DMEnableDisplay`,
   `DMDisableDisplay`) and the main one chosen (`DMSetMainDisplay`) to
   match. The menu bar overlay goes to the main display.
5. Pointer: the host pointer anywhere on any display, as guest global
   coordinates.
6. Not seamless: window and full-screen modes keep one display.

**Displays added and removed while the guest runs** (2026-12-08, the
owner's point that Mac OS can do this). It can, for a display whose
driver node was in the name registry at startup: `DMRemoveDisplay` takes
it off the device list and the desktop, and `DMNewDisplay` with the
driver's reference number and a depth mode (133, millions) puts it back
(`dm remove`, `dm new` in testctl; with mode 0 the call never returned).
`DMDisableDisplay` and `DMEnableDisplay` do the same less drastically.
So the limit is ours and is only this: the nodes are made at startup,
`displays N` of them, and a display beyond N cannot be added later. A
node made after startup would need the guest to open a native driver
for it then; not tried. What "not found" above stands for is narrower:
a display that is there from the first moment but off.

**Steps 2 to 5 as built** (same day), differently cut than planned:

- The seamless core works on a canvas: the box round the guest's
  displays, in guest global coordinates less its origin (`SetDisplays`,
  `OriginX/Y`; window regions and menu rectangles are moved to canvas
  coordinates as they are read). With one display there is no canvas:
  the frame is the host surface as before, origin 0,0, one entry in the
  display table. That path was checked after the change (window places,
  a drag, the highlight test).
- The host video code keeps the canvas: the main display's changed part
  is copied from the host surface, the others' frame buffers are compared
  with it row by row (`seamless_host_frame`).
- A host window per guest window and display (`HostWin::disp`), stacked
  together; seen with a window half on each display.
- Each display after the first has an overlay window of its own for
  menus and what a drag draws, shown while a menu is open or the button
  has been held for 6 ticks (`overlay_frame`).
- Once a tick `seamless_update_displays()` reads the guest's device list
  and matches the guest's displays after the first to the host's
  displays other than the primary, in the host's order: size (host
  display less its menu bar rows), there or not (`DMDisableDisplay`,
  `DMEnableDisplay`), position relative to the main one
  (`DMMoveDisplay`), and what the guest made of it is what is used.
  After a guest restart it is all asked again.
- The pointer on another host display is mapped through that display's
  rectangle; the other displays use the host pointer too.

Tried in the background VM with the real second display (1512 by 982,
right of the main one, lower) and with stand-ins (`xd N host X Y W H
[TOP]`, `nohost`, `realhost`): a window dragged to display 2 shows
there (seen in a capture of the host display); across the edge it shows
in two pieces; a drag outline and a contextual menu show in display 2's
overlay (read from the overlay's buffer, the host being locked by
then); display 2 switched off moves its window to the main display, on
again at another size, moved left of the main display (negative
coordinates, canvas origin -1280); guest restart. Idle cost of the
second display (1512 by 949): about 9% of a processor core.

Also tried: `displays 3` with two host displays (display 3 is switched
off when the hooks are in; given a stand-in above display 2 it comes on,
and where the Display Manager would not put it as asked it is used where
it is); the main display resized and back with three displays live; the
main display at thousands of colours with the others live (no fault; the
picture not looked at); a window moved across the edge ten times.

Not done or not checked:
- Nothing of this was seen by a person: real clicks and drags on the
  second display, the pointer crossing between displays, how it looks
  when the overlay appears.
- ~~The guest's displays must be asked for with `displays N`; it does not
  follow the number of host displays at startup.~~ Fixed 2026-12-10 on
  macOS: without the item, one per host display at startup.
- The main guest display is always the host's primary display. If the
  guest makes another display its main one (menu bar moved in Monitors),
  the menu bar is not shown.
- Until the hooks are in (some 10 s after the desktop), a display with
  no host display is on, 1024 by 768, with nothing showing it.
- Desktop mode (hotkey-F2) shows the main display only.
- Displays of different scale; Windows; lower depths on the others.
- Three and four displays with the new code.

Open questions: whether Mac OS 8.6 behaves the same; what the guest does
with windows on a display that is disabled (expected: moved to another,
not checked); whether accelerated drawing (`gfxaccel`), which compares
against the one frame buffer address, needs to know about the others;
displays of different scale on Windows.

Owner, same day: neither the highlight colour nor the desktop picture
matters; it is the depth. At thousands of colours or less the highlight
clears on the 3440 wide screen, which agrees with the row bytes (6880 at
thousands). Thousands of colours is the way round it for screens up to
4096 wide. Why the test disk clears it at millions is still not known.

**Found and put right** (same day). With a watch on writes to the
highlight's pixels: the highlight is drawn by QuickDraw, but taken away
by the Finder itself, which saves what was under it and copies that back
with a routine of its own. That routine reads the screen's row bytes from
the pixel map and keeps 13 bits of them (`clrlwi r27,r4,19`), where the
field has 14. Above 8191 it copies to the wrong rows. (Why the first
tests on the test disk seemed to clear it is not known; with the same
steps it sticks there too.) Mac OS 9's displays never had such rows,
which is the owner's guess as well.

The emulator now puts that one instruction right in the guest's memory
(`patch_finder_row_bytes()` in `video.cpp`): it looks for the four
instructions around it, 2 MB of guest RAM at each tick, and changes the
mask to 14 bits. Tried on the test disk at 2600 by 1100 in window mode and
on a copy of the owner's disk at 3440 by 1430 in seamless mode, both at
millions of colours: the highlight clears. Only this one place in the
Finder 9.0.4 has that mask; other software may make the same assumption
elsewhere. The debug watch used to find it is on the branch `dbg-hilite`,
which is not merged into main (`watch ADDR LEN` in testctl,
`WATCH_LOG=file`).

**Closed host windows stayed alive** (2026-12-08). The emulator's main
thread never returns to the host's event loop, so objects that macOS
calls leave for later release were never released, and every host window
that had been closed stayed in the window server's list (not on screen):
eight guest windows opened and closed left eight. The seamless work of
each tick now runs inside a release pool (`SeamlessPool` in
`video_sdl3.cpp`); the same test leaves none.

### M3: real backing store

Research, time-boxed. M4 does not depend on it and can run ahead of it or
alongside it.

- Backing store layer 2 in the extension, as far as phase 1 showed possible.
- Direct-drawing detection and per-application fallback to layer 1.
- Host compositing straight from the per-window buffers.

Exit: for the applications in the test set, a covered window keeps updating
in host thumbnails and Mission Control; the others fall back without
visible breakage.

### M4: decoration mapping and focus

- The decoration table, phase A rows first: close, collapse to minimise,
  zoom limits, activation in both directions, application switch.
- Phase B: host-driven move and resize with snapping.
- Keyboard focus rules: guest shortcuts go to the guest while a guest window
  has focus; host-global shortcuts stay with the host.
- Multiple displays (SheepShaver models one screen; start with the primary).
  See "Display changes and more than one display" above.

Exit: every row of the table behaves as specified on macOS and Windows, or
has a documented fallback.

### M5: Haiku

- Port SheepShaver to Haiku x86-64 through the Unix and SDL3 build, on your
  fork. Check SDL3's Haiku window support against the capability list.
- Bring the seamless front end up, then run the M1 to M4 exit checks there.

### M6: guest applications as host applications

- Each running guest application gets its own Dock, taskbar or Deskbar
  entry, icon and window group, and owns its windows.
- Likely one helper process per guest application on macOS and Haiku, fed
  through the front-end interface; Windows may manage with per-window
  application identities. To be confirmed when reached.
- Launching a guest application from the host, and quitting it from its
  host entry.

### Later

- Mac OS 8.6, then older guests.
- Linux testing and Wayland.
- Guest menus rebuilt as a native menu bar where the host has one.
- File drag and drop from the host, using the existing host-directory volume.

### Later: 3D acceleration for the guest (feasibility notes, 2026-12-07)

Nothing in the guest is accelerated by the GPU today; OpenGL, RAVE and
QuickDraw 3D run on Apple's software renderers under the interpreter.
Two routes were weighed: emulating a Rage 128 so that ATI's own drivers
load, or a paravirtual RAVE engine. Read from the 9.0.4 install (binaries
inspected in a scratch folder, none of it in this repository):

- `OpenGLRendererATI` touches no hardware. It imports only RAVE
  (`QuickDraw 3D Accelerator`), a few QuickDraw region and device-list
  calls, and OpenGLMemory. It accepts a RAVE engine whose gestalt
  selector 2 answers 1 and selector 3 answers 5 or less (read as vendor
  ID = ATI and engine ID, from memory of RAVE.h; not checked against the
  header). The call names are inferred from the import order.
- It passes about 44 distinct values between 1000 and 1068 in the tag
  argument, which is the engine-specific range: ATI-private state
  variables that an impostor engine would have to honour.
- Graphing Calculator calls RAVE directly, with only standard calls
  (find engine, gestalt, draw context, textures).
- The clean install has no ATI hardware driver. Those ("ATI Rage 128 3D
  Accelerator", "ATI RAVE Engine", "ATI Driver Update" and others) are
  only inside the installer's Tome archives and were not extracted.
- The emulator can already look up guest library functions
  (`FindLibSymbol`) and hand the guest host functions (`NativeTVECT`),
  so an engine can be registered with `QARegisterEngine` without
  PowerPC code of our own.

So the cheaper route is a host-backed RAVE engine: first with standard
RAVE only (Graphing Calculator, RAVE games), then answering as ATI with
the private tags so that Apple's OpenGL uses it. Costs either way: the
host side needs a depth buffer, so SDL's GPU API or Metal and not
SDL_Renderer; the result has to be copied back into the guest frame
buffer on every swap, because the seamless windows are built from it;
transform and lighting stay in the interpreter. Not verified: that RAVE
enumerates engines properly under SheepShaver.

The RAVE engine (branch `rave-engine`, 2026-12-07; merged into main
2026-12-09): first stage built.

- `SheepRazor/src/rave/rave.cpp` is the engine; `tools/rave/mkplugin.py`
  makes the plug-in file the guest loads from its Extensions folder
  (type `shlb`, creator `tnsl`, as the RAVE library looks for). The
  plug-in holds no engine: its initialisation routine jumps to the
  address at `XLM_RAVE_ENTRY`, and every method is one native op
  (`NATIVE_RAVE`) told apart by a number in r12. RAVE keeps its engine
  list per application, so the method entry points live in the plug-in's
  data section, one copy per application.
- Graphing Calculator only uses an engine whose vendor ID is 1 (ATI),
  and only if there is exactly one; it then reads engine ID and revision.
  The engine answers vendor 1, engine 5.
- Drawing is a plain rasteriser in host code that writes into the guest
  frame buffer (32 and 16 bit). It is a stepping stone that proves the
  interface: not GPU acceleration. Next is a backend on SDL's GPU API.
- Run: background boot of the bench VM with the plug-in installed and
  Graphing Calculator as a startup item. The engine was found and
  chosen, and the Surfaces demo drew through it (about 2300 triangles a
  frame, 1500 frames). Speed against Graphing Calculator's own renderer
  was not measured. Not run: textures, bitmaps, clip regions, memory
  targets, 16-bit screens, OpenGL (needs the ATI-private tags).

GPU backend (`SheepRazor/src/rave/rave_gpu.cpp`, 2026-12-07): SDL's GPU
API, one render pass per frame into a texture that is read back into
the guest frame buffer. Where no GPU device opens, or with
`RAVE_BACKEND=soft` in the environment, the rasteriser in rave.cpp
draws.

Shaders (2026-12-08): one source, `tools/rave/shaders/*.hlsl`, compiled
ahead of time by `tools/rave/mkshaders.py` into the checked-in
`SheepRazor/src/rave/rave_shaders.h`. Building the emulator needs no
shader tools; changing a shader needs glslang and spirv-cross (both in
Homebrew).

| GPU API      | Shader form                   | Run on                                               |
|--------------|-------------------------------|------------------------------------------------------|
| Metal        | Metal source, from the SPIR-V | macOS: emulator (Surfaces demo) and gputest          |
| Vulkan       | SPIR-V                        | macOS through MoltenVK (`SDL_GPU_DRIVER=vulkan SDL_VULKAN_LIBRARY=/opt/homebrew/lib/libMoltenVK.dylib`): emulator and gputest. Windows 11, native driver: gputest |
| Direct3D 12  | DXIL                          | Windows 11: gputest. It is SDL's default there       |

DXIL needs a `dxc` that signs its output, so it is compiled on the
Windows host (`mkshaders.py --dxc PATH`; scoop's dxc 1.9 is there under
`scoop\apps\dxc\1.9.2609\bin\x64`). Run without `--dxc`, the script
keeps the DXIL the header already has, so after changing a shader it
must be run once with it.

`tools/rave/gputest` builds rave_gpu.cpp without the emulator, draws
plain, depth-tested, textured, blended and shaded triangles into a
64x64 target and checks the pixels read back, over two frames. All
pass on the four combinations above.

Emulator on Windows 11 (2026-12-08, MinGW32 build of the `rave-engine` branch, test
folder outside the repository, started on the
desktop through a scheduled task since a program started over SSH has
no desktop). `libgcc_s_dw2-1.dll` and `libwinpthread-1.dll` from
`/mingw32/bin` must sit beside the executable. Same measurement as on
the Mac (1280x960, zoomed window, Surfaces demo, two 10 s windows; one
run each; processor use measured on the host over 9 s of each window):

| Drawn by                       | JIT off: window 1, 2                 | JIT on: window 1, 2                  |
|--------------------------------|--------------------------------------|--------------------------------------|
| Graphing Calculator's own code | 24.1 f/s, 42 ms; 12.1 f/s, 82 ms     | 52.7 f/s, 16 ms; 20.1 f/s, 40 ms     |
| RAVE engine, host rasteriser   | 46.7 f/s, 21 ms; 19.3 f/s, 51 ms     | 22.5 f/s, 44 ms; 11.3 f/s, 76 ms     |
| RAVE engine, Direct3D 12       | 52.7 f/s, 13 ms; 20.7 f/s, 36 ms     | 54.2 f/s, 9 ms; 22.1 f/s, 23 ms      |
| RAVE engine, Vulkan            | 52.9 f/s, 14 ms; 19.9 f/s, 37 ms     | 54.3 f/s, 9 ms; 20.9 f/s, 26 ms      |

(ms is processor time per frame, all threads.) The emulator uses 0.5 to
1 core, as on the Mac. An earlier table here showed 1.5 to 2 cores and
lower rates for some rows: the `fps` command itself was spinning on a
core, because `Delay_usec()` on Windows spins for delays under 2 ms.
It now waits on a high-resolution timer.

With the JIT the GPU backends keep the own renderer's frame rate for a
little over half its processor time; without it they double the rate.
Not understood: the host rasteriser runs at half speed when the JIT is
on (22.5 against 46.7 f/s), so with `jit true` and no usable GPU the
engine is slower than not having it.

Both are preferences. `rave` (default false) offers the engine at all:
when it is off the plug-in's initialisation fails and the guest behaves
as if the file were not there. `ravegpu` (default true) lets the engine
draw on the GPU; off, it uses the rasteriser.

Measurement, to repeat as this develops. Bench VM at 1280x960, Graphing
Calculator's window zoomed (3D pane 622x560), Demo > Surfaces, two 10 s
windows starting 15 s and 30 s into the demo (`rb-start.sh`,
`rb-measure.sh`, outside the repository; frames are counted with the new
testctl command `fps`, processor time is the whole emulator process):

| Drawn by                          | Window 1              | Window 2              |
|-----------------------------------|-----------------------|-----------------------|
| Graphing Calculator's own code    | 29.6 f/s, 23.2 ms/frame | 10.8 f/s, 64.6 ms/frame |
| RAVE engine, host rasteriser      | 53.1 f/s, 10.1 ms/frame | 18.6 f/s, 30.5 ms/frame |
| RAVE engine, GPU (Metal)          | 52.7 f/s, 11.2 ms/frame | 18.4 f/s, 34.0 ms/frame |

(ms/frame is processor time. RAVE rows are the mean of two alternating
runs; the first row is one run.) The engine nearly doubles the frame
rate over Graphing Calculator's renderer. The GPU does not add to that
here: with either backend the frame rate is set by the guest, which
spends about three quarters of the emulation thread in its own code
(the surface's geometry, in the interpreter). The engine's share of
that thread is 16% with the rasteriser and 6% with the GPU, most of the
6% being the read-back; the GPU's extra processor time is outside that
thread. The GPU should pay off with larger targets, textures and
blending, none of which this demo has. The window 1 rate is close to a
60 per second cap of the demo's own.

Compared with SheepStation (khawkins98/sheepstation, read 2026-12-09):
it emulates a Rage 128 Pro (PCI 1002:5046) and decodes the command
stream with a Metal compute kernel, only on its NewWorld machine with
9.2.2 and ATI's own drivers, and only for the Deus Ex combinations; its
latest recorded result is an empty white Deus Ex window. Neither project
has OpenGL. The RAVE engine here is the paravirtual route above,
on SDL's GPU API, and runs Graphing Calculator at 52.7 frames/s against
29.6 with its own renderer. Worth taking from theirs: comparing GPU
frames against a CPU reference, and counting rejected commands.

OpenGL, route 2 (branch `opengl`, 2026-12-09): a stand-in
for Apple's OpenGLLibrary, so that the guest's OpenGL calls reach the host
directly instead of going through RAVE with ATI's private tags.

- `tools/gl/mkgllib.py` makes the library ("SheepShaver OpenGL", fragment
  name `OpenGLLibrary` as Apple's, version 1). Every gl and agl export is
  a stub `li r12,N; b check`; the check jumps through `XLM_OPENGL_ENTRY`
  to the native op `NATIVE_OPENGL`, and `GLDispatch` in
  `SheepRazor/src/opengl/opengl.cpp` does the work. The function list is
  `tools/gl/functions.txt`; `mkfunctions.py` makes `gl_functions.inc`.
  Preference `opengl` (default false).
- Environment: `GL_LOG=path` traces every call (line-buffered),
  `GL_LOG_MAX` caps the trace (then agl calls only, and call counts every
  100 swaps), `GL_EXTENSIONS` replaces the extension string (empty by
  default).
- Installed on the bench disk only, with Apple's OpenGLLibrary taken out of
  its Extensions folder.
- A bug in both generators: the `cfrg` member size was written two bytes
  early, so the Code Fragment Manager found no fragment ("OpenGLLibrary
  could not be found"). The RAVE plug-in loaded anyway. Both now write a
  member byte for byte like Apple's (checked against Apple's library); the regenerated RAVE plug-in was run
  again (registers, Graphing Calculator's Surfaces demo draws through it).

Quake III Arena demo (first target; the installed game is on the bench
disk only). With the stand-in alone it reached its frame loop and quit
cleanly through its console, drawing nothing. Call mix with the JIT,
about 90 swaps a second while drawing nothing:

- Intro cinematic: per frame one `glTexSubImage2D` (512x256, RGBA,
  unsigned byte), `glOrtho(0, 640, 480, 0, 0, 1)` and one textured
  `GL_QUADS` in immediate mode. The first drawing target: it has a
  known picture.
- Game and menus, empty extension string: about 2000 `glArrayElement`
  calls a frame inside `glBegin(GL_TRIANGLE_STRIP)`, over client arrays
  (vertex 3 floats with stride 16, texture coordinates 2 floats, colour
  4 unsigned bytes).
- With `GL_EXT_compiled_vertex_array` offered, the same frames are a few
  `glDrawElements(GL_TRIANGLES, n, GL_UNSIGNED_INT)` between
  `glLockArraysEXT` and `glUnlockArraysEXT`, and no `glArrayElement`. So
  the back end should offer that extension and make `glDrawElements`
  fast; `glArrayElement` must still work. Not tried: offering
  `GL_ARB_multitexture` (`GL_MAX_TEXTURE_UNITS_ARB` answers 1 for now).

Drawing back end (2026-12-09): OpenGL 1.1 state in
`SheepRazor/src/opengl/gl_context.cpp`, drawn through `rave_gpu.cpp`
(SDL's GPU API), so it shares the RAVE engine's device and read-back.

- Vertices are transformed on the host CPU, clipped against w > 0 and
  the near and far planes (Sutherland-Hodgman), culled by signed area
  and handed over in window coordinates with 1/w. Lines and points
  become quads; polygon mode line and point work; flat shading takes
  the provoking vertex. Every draw is scissored to the viewport, and to
  the GL scissor when enabled.
- Texture environments: MODULATE, REPLACE, DECAL and ADD
  (`GL_EXT_texture_env_add`) map onto the engine's texture ops; BLEND
  reports itself. Mipmaps go to the GPU as levels.
  `glTexSubImage2D` updates a rectangle.
- Immediate mode, client arrays, `glArrayElement`, `glDrawArrays`,
  `glDrawElements` (8, 16 and 32-bit indices) and
  `glLockArraysEXT`, which keeps transformed positions for the locked
  range.
- `glClear` of the whole target is the render pass's load operation;
  a scissored clear is a quad.
- `aglSwapBuffers` (and `glFlush`/`glFinish` when drawing to the front
  buffer) reads the picture back and writes it into the drawable's
  pixel map. That map can be the screen or a GWorld, in millions or
  thousands of colours. Only where the port's visRgn and clipRgn
  allow, so windows in front are left alone. The context follows the
  port's size at `aglSetDrawable`, `aglUpdateContext` and every swap.
- Not done, each reported once on stderr and in the log as "not done
  yet": display lists, lighting, fog, stencil, texture coordinate
  generation, clip planes, logic ops, 1D textures, `glDrawPixels`,
  `glBitmap`, `glCopyPixels`, `aglSetFullScreen`, `aglSetOffScreen`,
  `AGL_BUFFER_RECT`, ports of 256 colours or fewer. (The pixel format
  still answers with the stencil size asked for: Quake's `gfxinfo` shows
  `stencil(8-bits)`.) Any call without a
  case reports its own name. `glPushAttrib` saves and restores
  everything regardless of its mask. There is no software fallback for
  hosts without a GPU device (Haiku).
- `tools/gl/gltest` builds `opengl.cpp`, `gl_context.cpp` and
  `rave_gpu.cpp` around a pretend guest (memory, a 640x480 screen, a
  CGrafPort and a GWorld). It calls `GLDispatch` with arguments in
  registers and on the stack as a PowerPC caller would, and checks 60
  pixels and values. The checks cover clear, present, visRgn, depth,
  blending, textures, texture environments, mipmap levels,
  `glTexSubImage2D`, scissor, viewport, culling, clipping behind the
  eye, the client array paths, lines, points, `glReadPixels`, a
  16-bit GWorld and a window that shrinks. All pass on Metal.

Quake III with the back end: the id logo cinematic plays, and the main
menu and the level chooser draw correctly. No call Quake made was
missing. The whole picture is dim: Quake reports "GAMMA: hardware w/ 1
overbright bits", so it halves every colour (the cinematic quad is
drawn with `glColor3f(0.5, 0.5, 0.5)`) and expects a gamma ramp to double
them; not traced to the video driver's `cscSetGamma`. The SDL3 build drops every guest gamma ramp
(`ApplyGammaRamp` in `video_sdl3.cpp` is empty since SDL3 has no window
gamma), so this affects any program that sets gamma, not only Quake.
Not yet tried: a level or demo, the compiled vertex array extension,
and a frame rate without `GL_LOG`.

Guest time base bug, found on the way (affects every program, not only
OpenGL): the guest's time base (`mftb`, hence `UpTime()`) was host time
since the host's boot on macOS and since 1970 on Linux; only Windows
counted from the emulator's start. Quake III keeps uptime as int
milliseconds, which stops at 2^31 ms (24.8 days): on a Mac up 29 days its
clock stood still and it hung in the intro cinematic. Now the time base
counts from the emulator's start in the interpreter (`get_tb_ticks`), the
AArch64 JIT (`mftb`) and the 68k `Microseconds` patch (same host clock as before, only from
the emulator's start), so that `UpTime()` and `Microseconds()` should
agree as on a real machine; not checked by reading both in the guest.
Run under both the JIT and the interpreter (Quake reaches its frame loop
under each). Built only with Xcode; the Unix and Windows builds of the
branch were not run. A candidate upstream fix; not sent.

testctl `regs` (new): pc, lr, ctr, r1, r2 and the return addresses along
the stack's back chain. A sample while the CPU runs; under the JIT, pc is
the start of the block.

### Later: a JIT for Apple silicon hosts (branch arm64-jit, 2026-12-09; merged into main)

The AArch64 JIT from rcarmo/macemu-jit (ba4a541f, Rui Carmo), with the
W^X helper from khawkins98/sheepstation (70b399bb), compiles PowerPC
blocks straight to arm64. It is built on macOS arm64 and runs only when
the `jit` preference is on, from the outermost `execute()`; the
interpreter's block linking stays. Changes it needed here: register
offsets from this tree's `powerpc_registers` (the parent has 64-bit
register halves this one lacks); guest memory at `VMBaseDiff` instead of
0; SheepShaver's opcodes through `execute_sheep()`; icbi through the
CPU; isync, lswx and stswx left to the interpreter.

A checker (built with `-DPPC_A64_JIT_VERIFY=1`) runs each block on the
interpreter first, undoes it, runs the compiled code, and compares. It
found the two CR0 bugs fixed on the branch. A third bug, a full block
table flushed in the middle of a compile, was outside what the checker
sees (it turns chaining off) and was found from the crash: one boot in
five died at the same point. After the fixes: no difference in 846
million checked blocks, 20 boots and 4 demo runs without a crash.

Measured on the same build (bench VM, Graphing Calculator's demo):

| | Interpreter | JIT |
|---|---|---|
| Demo, window 1 | 30.5–31.0 f/s, 23 ms CPU a frame | 34.8–39.1 f/s, 19–20 ms |
| Demo, window 2 | 11.4–11.6 f/s, 64–65 ms | 14.1–15.4 f/s, 51–55 ms |
| Boot to Graphing Calculator | 16–17 s | 19–20 s |

The gain was small because most of the code was compiled many times
over. Any icbi over compiled code flushed the whole code cache, since
blocks branch directly into one another and nothing recorded who
branched where; the guest reuses memory for code often enough that a
boot compiled about 1.1 million blocks.

Per-block invalidation (2026-12-09). Every exit that may chain is now a
recorded site: its standard epilogue is always emitted, and linking
replaces its first word with a branch to the target's chain entry. When
guest code changes, only the blocks over it are dropped: the exits
linked to them get their epilogue word back, their own exits are
unlinked and freed, and their table entries are reused. A page index
finds the blocks a changed range touches. With blocks no longer thrown
away, the 8 MB code cache and the 16,384-block table filled within a
boot, so they are now 64 MB and 65,536 blocks. Everything is still
reset when either fills: in one boot and demo run on the final build,
the block table filled twice during the boot and the code cache once
during the demo. The table is the cheaper one to grow if that matters;
boot time does not depend on it (below). The list of
addresses that do not compile is now cleared only where code changed
(Graphing Calculator writes code as it runs, and each write had made
the JIT retry about 330,000 failed compiles a demo run).

Checked, on the build before the last change (which only narrows the
icache sync after many patches to the part of the cache in use):
`SS_JIT_CHECK=1` (the tables after every drop, in full every 128th drop
and 1024th insert) through a boot and a demo run, no failure; the
comparing build, 854 million blocks, no difference; 24 boots and 4 demo
runs without a crash. The final build: 5 boots and 4 demo runs without
a crash. The comparing build turns chaining off, so the unlinking is
covered by the table check and the runs only. `SS_JIT_FULL_FLUSH=1`
brings back the old flushing, for bisecting.

Three rounds in one session, each with one boot and one demo run per
build, alternating (bench VM, boot timed to Graphing Calculator):

| | Interpreter | JIT before | JIT now |
|---|---|---|---|
| Demo, window 1 | 29.8–30.5 f/s, 23 ms CPU a frame | 32.8–37.5 f/s, 19–21 ms | 53.4–53.7 f/s, 12.5–12.7 ms |
| Demo, window 2 | 11.3–13.3 f/s, 59–64 ms | 12.8–15.0 f/s, 54–58 ms | 18.6–19.1 f/s, 34–35 ms |
| Boot to Graphing Calculator | 18 s, 16 s CPU | 20–23 s, 19–20 s CPU | 18–19 s, 16 s CPU |
| Blocks compiled, boot and demo | | 18.2–20.5 million | 319,000–326,000 |

The demo's first window now runs about 75% faster than on the
interpreter, its second about 50% faster. Boot is level with the
interpreter, not faster, and no longer depends on how much is compiled:
with the old flushing turned back on (and the new sizes), a boot
compiles 338,000 blocks and still takes 18 s.

At the old sizes (8 MB, 16,384 blocks, as upstream has them), two
alternating rounds against the JIT before, same bench: boot 17–19 s
(before 20 s), demo 49.4–49.7 and 18.1–19.0 f/s (before 33.6–33.9 and
13.5–14.9), 1.18–1.19 million blocks compiled (before 18.0–18.1
million). Everything is reset 74–77 times instead of ~2: in one run the
code cache filled 47 times and the table 28. `SS_JIT_CHECK=1` there: 1,832
table checks, no failure. So most of the gain does not need the bigger
tables, but they cut compiles by a further factor of four.

The change is ported to upstream (rcarmo/macemu-jit) on a local branch
of its clone, `sheepshaver-jit-per-block-invalidation`, with their
sizes, in-place writes flushed with `jit_cache_flush` (they have no
W^X window), and a PR description drafted; nothing pushed. It is only
compiled there (clang on macOS, both with and without their benchmark
counters) and passes their two grep-based contract scripts; it has not
run on Linux arm64.

Next, in order:

1. Compile what most often ends a block early (XO 103, opcodes 63 and 4).
2. Run the seamless hooks' nested `Execute68k` calls, the Finder
   highlight test and a soak with the JIT on; then decide whether it can
   be on by default.

A fourth bug was fixed later on the branch: bdnzt and bdnzf lost their
CTR test to a pending CR0.

Windows and Linux on arm64 are not built yet. Linux on arm64 is a goal,
to be tested on a Raspberry Pi.

### Later: NewWorld ROMs and Mac OS 9.2.2 (open, 2026-12-09)

SheepStation boots universal 9.2.2 with the v02.28 NewWorld ROM, on
macOS 26.2 or later on Apple silicon only. It is one squashed commit
(b1926a18) on cebix 2f9cbc40, so there is no history to merge from, and
its README asks modified versions to use another name. With its
coherent memory, guest logical and physical addresses differ: low memory
still reads correctly, but the seamless reader, which runs on the SDL
thread, would need its translated route. It has one display, and
host-driven mode changes hang under the ATI driver. The ROM used here
is not one it admits. The options were:

- A1: our seamless work on its classic (OldWorld) mode with 9.0.4.
  Weeks.
- A2: our seamless work on its NewWorld mode with 9.2.2. Months.
- B: its NewWorld support moved into this tree. The most work, A2 plus
  the integration, and it ties the result to Darwin and arm64.

Chosen (2026-12-09): B, written for this tree and kept portable across
hosts and architectures, with SheepStation as a reference to read and
compare against, not code to merge. The comparison below says which of
its two machines to model it on.

### New Classic against the full NewWorld machine (2026-12-09)

SheepStation runs 9.2.2 in two ways. Its full machine runs Apple's
NanoKernel on an emulated MMU, with models of the real devices (ATI
video, AWACS sound, Cuda, ATA, Ethernet). Its New Classic mode replaces
the NanoKernel with a host "PseudoKernel", maps memory one to one,
turns virtual memory off, and serves the devices at a high level, which
is how SheepShaver already runs 9.0.4.

Both ran the same installed 9.2.2 disk, a fresh copy for each run, with
256 MB and 640×480 in millions of colours. The disk was installed by
the full machine from the retail CD; the eMac restore CD refuses to
install anywhere but on its original hardware. Both got the same
scripted input, and their screenshots were compared step by step.

| | Full machine | New Classic |
|---|---|---|
| Boot to the Finder | 19.5–20.0 s | 12.7–12.9 s |
| TaskMaker: new player, game, save prompt | works | same screens |
| Kid Pix: 256-colour switch, main menu | works | same |
| Kid Pix: open a module (paint, Stampimator) | works | hangs |
| Graphing Calculator, 2D | works | same |
| Graphing Calculator, 3D | draws nothing, Apple's demo included | draws |
| Stickies, SimpleText (type and save), Apple System Profiler, Calculator, Scrapbook, Key Caps, QuickTime Player | work | same screens, but Key Caps shows another keyboard type |
| Sherlock 2: search for "kid" | works | same screens |
| Internet Explorer 5 via "Browse the Internet" | launches; reaches the network (Apple's old start page fails its TLS check) | launches; no network in this setup, so the page fails to load |
| Finder copy of the Kid Pix folder | works | works, faster |
| Restart | back at the Finder in 19.5 s | black screen; the guest never comes back |
| Shut Down | clean power-off | clean power-off |
| Free space shown for the 4 GB disk | 3.45 GB | 5.71 GB |

What is known about each difference:

- **Kid Pix (found and fixed in the scratch reference build):** it
  plays a sound and queues a callback after it. The callback clears a
  "sound playing" slot, and the main menu waits for that slot, with no
  timeout, before it opens a module. New Classic's sound goes through a
  bridge to Apple's own AWACS sound component, which hands each buffer
  over with a completion routine. The bridge only calls those routines
  when its "refill" wrapping is on, and that defaulted to on for the
  full machine only (`NS_M18_AUDIO_REFILL`, `MachineProfileIsNewWorld()`).
  On New Classic each buffer was copied to the host once and its
  completion never reported, so the Sound Manager never finished the
  buffer command and the callback queued behind it never ran. With the
  wrapping on for New Classic too (a one-line change to that default),
  the whole Kid Pix flow passes, three runs out of three in one session,
  on a disk with sound output set up; all 20 completions were delivered.
  One earlier run crashed the emulator while quitting Kid Pix (a
  segmentation fault, reported by the reference's PseudoKernel while it
  was running 68k code), after the script had quit the
  paint module directly; it did not come back in the later runs and is
  not diagnosed. For our own 9.2.2 work: every sound buffer handed to
  the host must report when it has been played.

  2026-12-09, later: the same fix, rebased on the reference's newer
  tip, is on a local branch of the reference's own clone, with a pull
  request body drafted (nothing pushed). Against its tip, in an A/B
  with one boot each, the old default called 0 of 3 completions and
  Paint never opened; the new one called 18 of 18. Over five boots of
  the tip with the fix, Paint opened 8 times out of 8 and the whole
  flow passed 5 times out of 8. Kid Pix is not reliable on New Classic
  yet:
  - In three boots (one on the tip, two on the older build), the
    emulator died reading guest address 0x10010000, 64 KB past the end
    of the 256 MB of guest RAM, in `vm_read_memory_4` or
    `ppc_data_read_1`, while the PseudoKernel ran 68k code, after Paint
    had opened. Every wrapped completion had been called in each.
  - Twice on the tip, Stampimator failed: an "error type 10" in Kid Pix
    once, and once Stampimator would not go back to the menu.
  - Once on the older build, Kid Pix's menu never drew. Four more
    boots with the completion counts on did not repeat it.
  None of these is diagnosed. The earlier quit crash may have been the
  same 0x10010000 read; its address was not recorded.
- **Restart:** the guest's shutdown sequence runs to the end (its MP
  tasks and processes are ended), then nothing is logged and the guest
  sits idle. The final reset request is not served. Whether our 9.0.4
  build handles Restart was not checked.
- **Free space:** the shown figure is wrong only. Both disks check
  clean with fsck_hfs afterwards, and the saved SimpleText note and the
  copied Kid Pix folder (data and resource forks) are identical on both.
  The full machine's disk holds 270 MB more because of its VM Storage
  file: virtual memory is on there and off in New Classic.
- **Key Caps:** the keyboard type differs. Not diagnosed.

Nothing found so far needs the NanoKernel or an MMU. Only the Kid Pix
hang has been looked into deeply enough to say that with any
confidence, and it was a missing sound completion.

Not tested yet:

- Networking in New Classic; these runs gave it none.
- An idle soak.
- An interpreter-only run.
- The limits SheepStation lists for New Classic: no USB, CD or virtual
  memory, only the first partition, and some applications (Photoshop
  7.0.1) crash.

Direction: you prefer a New Classic-style machine to full emulation if
it can match it, and nothing found so far rules that out. So our 9.2.2
support is modelled on New Classic, a high-level machine without the
NanoKernel, and grown from this tree's 9.0.4 design. The four gaps
above are its first tests, and the full machine stays the reference to
compare against. Parity is not reached yet: Restart is a blocker, and
the Kid Pix fix is only in the reference build.

The disk images, results and test scripts are outside the repository.

### Icons from the logo (2026-12-10)

The application, `.sheepvm` and Windows icons now show the shorn sheep and
razor from SHEEPRAZOR.jpg instead of SheepShaver's woolly sheep.

- The logo is drawn on a grid of 9.46 x 10.165 px cells (fitted to its
  edges; the cells are not square), with a finer dither inside. The sheep
  is 66 x 44 cells. Each cell's mean colour, snapped to a 12-colour
  palette, makes `tools/icon/sheep.png`; the dither becomes flat mid
  tones. Paper colour joined to the outside is transparent; the eye
  whites and the blade's glints, enclosed by outline, stay.
- `tools/icon/mkicons.py` scales it: whole pixels per cell at 2 or more
  pixels a cell, averaging below that, and from 0.22 to 0.4 pixel a cell a
  filter that keeps the outline (16 and 24 px).
- The `.sheepvm` icon puts the sheep in front of a plain monitor, drawn
  at the same cell size.
- The macOS 26 icon (`SheepShaver.icon`) has the art at 12 px a cell, with
  no offset and translucency off, so the pink is not washed out.
- SheepShaverGUI.ico (the Windows settings program) still shows a compact
  Mac; it has no sheep to replace.
- Open: a hand-drawn 16 px sheep would read better than the filtered one.

### A signed macOS build (2026-12-10)

The first build for posting: Release, arm64, signed with a Developer ID
and the hardened runtime, and notarized. Apple accepted the 0.1.0 build
of 9a6cbcc9 with no issues; the ticket is stapled, and Gatekeeper accepts
the app unpacked from the release zip as "Notarized Developer ID". The zip,
SheepRazor-0.1.0-macOS-arm64.zip, has SHA-256
5d2751737de230062babab1ada41416a8b1496f6ae5caf2504fc3702576bbb69.

- The repository was renamed SheepRazor. Before the first push under that
  name, the history was rewritten to take out local paths, machine names
  and share names (in PLAN.md and an early AGENTS.md). Commit dates,
  authors and messages are unchanged, except that two messages now cite
  the rewritten hashes of the commits they name.
- SDL3 comes inside the app (`Contents/Frameworks/libSDL3.0.dylib`,
  reached through the `@executable_path/../Frameworks` run path). The
  Homebrew library cannot be used: it is built for macOS 27 and later, and
  the hardened runtime refuses a library signed by someone else. SDL
  3.4.22 is built from its release source with CMake for arm64 and a
  macOS 12 minimum, the app's own.
- Source paths are mapped out of the binaries with `-ffile-prefix-map`
  (in OTHER_CFLAGS for the app, CMAKE_C_FLAGS and CMAKE_OBJC_FLAGS for
  SDL). The linker's debug map still names the object files in the build
  folder, so `dsymutil` saves a dSYM and `strip -S` removes the map before
  signing. The other symbols stay, so crash reports keep function names.
- Signed inside out: the SDL library, `Resources/etherhelpertool`, then
  the app with SheepShaver.entitlements. The JIT's code cache is mapped
  with MAP_JIT, so the entitlements now name `allow-jit`;
  `allow-unsigned-executable-memory` stays from upstream.
- Checked on a signed build of the previous commit (same sources):
  `SS_JIT_SELFTEST` passes (25 of 25), a clean 9.0.4 disk boots to the
  Finder in 10 s with the JIT, RAVE and OpenGL on, and the process loads
  the bundled SDL3.
- Checked on the stripped, signed build of 5201cf96: the same disk in
  `screen seamless` with sound and `ether slirp` reaches the Finder in
  12 s, `hostcheck.py` matches 6 of 6 windows, and standard error shows no
  audio or network faults. The bundle and the plug-ins hold no local
  paths or names.
- hostcheck.py had kept its compiled window lister from before the
  rename, which still looked for "SheepShaver" windows and so found none.
  The lister is now named after a hash of its source.
- The app's version (CFBundleShortVersionString and CFBundleVersion) is
  now SheepRazor's own, starting at 0.1.0. The project's "Preprocess
  Info.plist" build phase writes it. `version.h` keeps upstream's 2.5,
  the version of the emulator core.
- The first release is 0.1.0, marked on GitHub as a pre-release: only
  arm64 is built, and it has run only on macOS 27.2.
- Checked on the signed build of 9a6cbcc9 (0.1.0): `SS_JIT_SELFTEST`
  0 of 25 failed; seamless with sound and slirp reaches the Finder in
  11 s and `hostcheck.py` matches 6 of 6 windows.
- Not yet: an Intel or universal build, and a run on macOS before 27.

### GitHub and the source folder (2026-12-10)

- The project is on GitHub as ibraud/SheepRazor, created private: Actions
  off, immutable releases on, rulesets that keep `main` from deletion and
  force pushes and `v*` tags from deletion and moves. Only `main` was
  pushed. The private server stays `origin`.
- The top folder `SheepShaver/` is now `SheepRazor/` (a pure rename; no
  file inside changed for it). Paths in the docs, tests, tools and
  `.gitattributes` follow. Left with the old name on purpose: upstream's
  own documents (README.upstream.md, `src/MacOSX/XcodeBuildHowTo.txt`),
  the CVS tarball target in `SheepRazor/Makefile`, product-name strings,
  the GResource and D-Bus paths of the GTK prefs editors, and the Xcode
  project, scheme and entitlements file names.
- Upstream merges now depend on git's rename detection for files under
  `SheepShaver/`. Checked with a made-up upstream commit: a change to an
  existing file lands in `SheepRazor/` cleanly; a new file lands there
  too but is reported as a "file location" conflict, unless the merge
  runs with `merge.directoryRenames=true` (set in this clone's config).
  Patches for upstream have to be made on upstream's layout, with
  `SheepShaver/` paths.
- Release v0.1.0: tag `v0.1.0` on 9a6cbcc9, pushed; the release is a
  draft pre-release with the zip and SHA256SUMS. Its notes describe the
  whole project, as the first release. From the next release on, notes
  list only what changed since the previous tag (AGENTS.md, "Releases"),
  and point to README's new "Getting started" section for setup. README
  also gained a "Download" section that links the Releases page.
- `hformat -l "Macintosh HD"` on a fresh `mkfile -n 1g` file gives a bare
  HFS volume, laid out like the guest-initialized test disk (master
  directory block at offset 1024, no partition map). Added as a second
  `disk` to the clone VM in window mode, it mounted on the Finder
  desktop with no dialog. Installing Mac OS onto such a volume was not
  tried.
- Published (2026-12-10): the v0.1.0 pre-release, then the repository
  made public. Checks done first:
  - the 148 commits that are ours alone carry only the noreply address;
  - their messages and added lines contain no private email, hosts,
    share or local paths, VM names, AI trailers, keys or serial numbers;
  - no file over 300 KB was added, nor any ROM, disk image or Apple
    text;
  - GitHub holds only `main` and `v0.1.0`;
  - the release notes are clean;
  - outside code is credited in COPYRIGHT.

  Secret scanning and push protection were still off at that point.
- Secret scanning and push protection turned on after going public
  (2026-12-10); no alerts.
- README screenshots (2026-12-10), in `docs/screenshots`: seamless mode
  on the user's desktop, and the Quake III demo in window mode. Saved as
  sRGB JPEGs without metadata. The originals carried the host display's
  calibration profile, named with its date.

### Known: window mode redraws at 7.5 frames a second (2026-12-10)

Seen with the 0.1.0 build on the clone VM in `screen win/1024/768`: the
pointer moves in jumps, even in the Finder with the guest idle (8% CPU;
the redraw thread slept through 98% of a 3 s sample).

Cause, from the code: in window mode, `video_refresh_window_static`
copies the guest frame to the host only every `frameskip` ticks of the
60 Hz redraw thread. SheepShaver's default `frameskip` is 8, unchanged
since the first import in 2002, so the frame is copied 7.5 times a
second. The pointer is part of the guest frame (`hardcursor` is off), so
it moves at that rate too. Seamless mode has its own redraw path and is
not affected. (Wrong: seamless mode finds what changed through the same
compare and follows `frameskip` too; see "Frame presentation and idle
CPU" below.)

With `frameskip 1` in the clone's prefs, the user found the pointer and
Quake "much better" (2026-12-10). The redraw thread then worked about 15%
of the time with Quake running, against about 2% at 8 with the guest
idle; the two are not a fair comparison. The idle CPU cost was not
measured: Quake was already running. README's starting prefs and AGENTS.md now set
`frameskip 1`.

Not yet checked: whether Quake's OpenGL output reached the window at
7.5 frames a second before, or only the pointer did.

Candidate fix: a default of 1 in this tree, after measuring the idle CPU
cost. Done: `frameskip` defaults to 1 since main fabd8e3f (2026-12-10,
the user's decision; still settable in the prefs). The cost is measured
below, under "Frame presentation and idle CPU".

### Frame presentation and idle CPU (2026-12-10)

Question: what `frameskip 1` costs, and how to keep the redraw and the
idle guest cheap.

**The cost of `frameskip 1`, first measurement.** Main fabd8e3f; window
mode 1024 by 768, `jit true`, `nosound`, `idlewait true`, a fresh copy
of the clean 9.0.4 disk; idle at the Finder; CPU of the whole process
over 30 s, starting 90 s after launch.

| Run | frameskip | CPU, % of a core | Load (1/5/15 min) |
|---|---|---|---|
| 1 | 1 (default) | 11.9 | 27.2 / 14.1 / 13.4 |
| 2 | 8 | 7.3 | 18.9 / 19.1 / 15.8 |
| 3 | 1 (default) | 12.5 | 12.4 / 16.5 / 15.2 |
| 4 | 8 | 7.3 | 12.5 / 15.4 / 15.0 |

Means: 12.2% at 1, 7.3% at 8. `frameskip 1` costs about 5 points of a
core with the guest idle, and 7.3% at 8 is itself high for a guest
doing nothing.

**Method of the measurements that follow.** A script starts the build
on a fresh copy of the clean 9.0.4 disk, with the prefs above and
`testctl`, waits for the Finder, waits 20 s more (seamless runs: 15 s)
and measures 30 s (seamless: 25 s). It reads the process and each
thread from libproc: CPU time, cycles, instructions and timer wakeups.
Unless a row says otherwise, the binary is started directly with
`SDL_MAC_BACKGROUND_APP=1`. "Pointer" has testctl move the guest pointer
in a circle 30 times a second. Load averages were 8 to 54 throughout:
other agents' emulators and builds ran at the same time. Instructions a
second are the steady figure. CPU time also depends on which cores the
threads run on, as the next table shows.

**Why the first table reads higher.** Same build (main fabd8e3f), idle,
`frameskip 1`, two runs of each:

| Launch | Wait after the Finder | CPU, % of a core | Redraw thread | Main thread | Mcycles/s | Minstr/s |
|---|---|---|---|---|---|---|
| binary | 80 s | 5.8, 6.3 | 2.5, 2.8 | 3.2, 3.4 | 156, 161 | 246, 250 |
| `open -g` | 80 s | 13.8, 13.2 | 7.3, 6.6 | 6.3, 6.3 | 232, 271 | 246, 258 |
| `open -g` | 20 s | 14.4, 12.5 | 7.2, 6.4 | 6.9, 5.8 | 242, 253 | 263, 258 |

The same instructions take about 1.6 times the cycles and 2.2 times the
CPU time when the app is opened in the background with `open -g`: its
threads run on slower cores or clocks. `ps -M` shows the same thread
priorities both ways, so the cause is not identified; a guess is that
macOS puts a hidden app started in the background on the efficiency
cores. The time since launch makes no difference. The first table's
12.2% matches this table's `open -g` rows, so the two sets of
measurements agree. Activity Monitor shows figures like the `open -g`
ones for a VM left in the background.

**The cause: efficiency cores (2026-12-10).** The final build of the
changes below, window mode, idle, two runs of each, interleaved. A
scratch reader of `proc_pid_rusage` (flavour 6) gave the share of CPU
time on performance cores and cycles per CPU nanosecond:

| Launch | CPU, % of a core | Minstr/s | On P-cores | GHz |
|---|---|---|---|---|
| binary, `SDL_MAC_BACKGROUND_APP=1` | 3.0, 3.4 | 128, 145 | 100%, 94% | 3.04, 2.96 |
| `open -g`, `--env SDL_MAC_BACKGROUND_APP=1` | 6.4, 6.5 | 126, 156 | 3%, 16% | 1.86, 2.18 |
| `open -g` | 5.9, 6.5 | 122, 151 | 4%, 12% | 2.04, 2.10 |

- The work is the same. Started through Launch Services, the app runs
  on the efficiency cores, where it takes twice the CPU time.
- These are the same every way:
  - QoS: 87% user-interactive, 13% legacy;
  - thread priorities: 46 on the main thread, 31 on the redraw thread;
  - wakeups: 123 a second.

  App Nap is not slowing it: it would cut the wakeups.
- The activation policy makes no difference: the hint changes nothing
  under `open -g`.
- RunningBoard gives both kinds the same role, user-interactive
  non-focal.
- A likely mechanism, not confirmed: a binary started from a shell stays
  in the shell's coalition. Here that is the frontmost Terminal's, and the
  scheduler favours a focal coalition's threads. An app started through
  Launch Services gets a coalition of its own, and at low load the
  scheduler keeps that on the efficiency cores while it is not frontmost.
- The emulation thread's `nice(1)` (upstream, main_unix.cpp) applies to
  all three launches.
- **Which matches a Finder launch:** a Finder launch is a Launch Services
  launch, like `open -g`. A VM left idle behind other apps is the
  `open -g` case. Idle figures from here on use `open -g` with the hint,
  which keeps the app from taking the focus.
- Frontmost cannot be measured without taking the focus. For a game
  being played, the binary launch, in the frontmost Terminal's
  coalition, is the nearer stand-in, and the Quake runs use it.
- Instructions a second do not depend on the cores, and are the figure
  to compare. Efficiency cores also use less energy, so twice the CPU
  time there is not twice the power.

**The baseline by `frameskip`** (main fabd8e3f, window mode, two runs
each):

| Guest | frameskip | CPU, % | Main thread | Redraw thread | Minstr/s |
|---|---|---|---|---|---|
| Idle | 1 | 5.1, 5.2 | 3.0, 3.1 | 1.9, 2.0 | 265, 265 |
| Idle | 2 | 4.9, 3.8 | 3.8, 2.8 | 1.0, 0.9 | 210, 205 |
| Idle | 8 | 5.3, 3.4 | 4.5, 3.0 | 0.6, 0.3 | 159, 167 |
| Pointer | 1 | 6.9, 8.0 | 3.9, 4.4 | 1.7, 2.2 | 312, 317 |
| Pointer | 2 | 6.2, 7.1 | 4.0, 4.7 | 1.0, 1.1 | 259, 261 |
| Pointer | 8 | 5.2, 7.8 | 4.2, 6.3 | 0.4, 0.7 | 197, 196 |

Going from 8 to 1 adds about 100 million instructions a second: the
redraw thread compares the whole 1024 by 768 frame with its copy 60
times a second instead of 7.5. That is 1.3 to 1.7 points of a core
started as a binary, about 5 started with `open -g`. Wakeups were 123 a
second in every run: the redraw thread's 60, the guest tick's 60 and a
few others.

**Seamless mode follows `frameskip`.** It finds what the guest changed
through the same compare (`video_refresh_window_static`), and on a
display of 100 Hz or more its redraw thread runs at 120 Hz. With the
old default of 8 it compared 15 times a second; the VMs here all set
`frameskip 1`, so they compared 120 times a second. README and AGENTS.md
said that seamless mode ignores the setting; both are corrected. Idle,
one guest display, on the 3440 by 1440 120 Hz display, main fabd8e3f:

| frameskip | CPU, % | Redraw thread | Main thread | Minstr/s |
|---|---|---|---|---|
| 1 | 25.6, 23.5 | 18.9, 18.0 | 6.6, 5.4 | 1638, 1629 |
| 8 | 7.1 | 2.4 | 4.6 | 410 |

So the new default of 1 made seamless VMs without a `frameskip` line
cost about 25% of a core at idle, until the changes below.

**Where the idle time goes** (window mode, `frameskip 1`, before the
changes; from the runs above and a 5 s `sample`):

- The redraw thread's compare: about 100 Minstr/s (above).
- The Finder row-bytes search (`patch_finder_row_bytes`, video.cpp):
  2 MB of guest RAM searched at each 60 Hz tick, about 50 Minstr/s. It
  is needed only while a display has rows over 8191 bytes.
- The main thread: the guest's own idle work through the JIT, and the
  JIT compiling. Over the last minute of a run with `SS_JIT_STATS`, the
  guest idle, each 5 s count gave 15 to 36 compiles a second (about as
  many blocks dropped) and 200 to 270 range invalidations a second. The sample
  put about 1.5% of a core in the compiler. Left to the JIT work.
- Presenting is cheap at idle: `present_sdl_video` already returns
  early when nothing changed and uploads only the changed rectangle.

**Changes** (in `video_sdl3.cpp` and `video.cpp`):

1. The Finder search runs only while some display has rows over 8191
   bytes (wider than 2047 pixels at millions of colours).
2. The compare looks at whole lines first. In each 64-line band it skips
   the unchanged lines at the top and bottom with one `memcmp` per line,
   then compares 64-pixel boxes only between the first and last changed
   lines. This was 1.4 to 2 times faster on a performance core in a
   bench of the compare alone.
3. Quiet compare: after 15 compares in a row find nothing, and while no
   host event comes in, the frame is compared 15 times a second instead
   of at every refresh. A change found, or any host event, brings back a
   compare at every refresh. The extra displays' compare in seamless
   mode backs off the same way, except when the canvas has just been
   laid out. (Since 2026-12-11, after 10 seconds instead: see "The quiet
   threshold" below.)
4. Seamless mode: the redraw thread wakes the emulation thread to
   present between guest ticks only when something changed or host
   events came in, not 120 times a second regardless.

Change 3 costs latency only: a change the guest makes on its own after a
quiet spell reaches the host up to 1/15 s (67 ms) late; the next ones
reach it at full rate. Nothing is lost: each compare is against the copy
of what was last sent, so a skipped refresh's changes are found by the
next one. With change 4, while nothing changes and no input comes in,
seamless mode reads host events at the guest's 60 Hz tick rather than
at 120 Hz. Changes on the extra displays are then presented at the next
guest tick.

**Before and after**, window mode, `frameskip 1`, two runs each. Change
4 acts only in seamless mode. The rows for change 1 alone and for
changes 1 and 2 come from a build with switches to turn changes 2 and 3
off; the switches are not in the commit:

| Build | Guest | CPU, % | Main thread | Redraw thread | Mcycles/s | Minstr/s |
|---|---|---|---|---|---|---|
| Before | Idle | 5.0, 5.1 | 3.1, 2.9 | 1.8, 2.1 | 145, 147 | 270, 261 |
| Change 1 | Idle | 5.5, 4.4 | 2.9, 2.5 | 2.5, 1.7 | 146, 131 | 217, 215 |
| Changes 1, 2 | Idle | 3.6, 3.9 | 2.6, 2.6 | 0.9, 1.2 | 106, 110 | 203, 201 |
| Changes 1 to 3 | Idle | 3.2, 3.0 | 2.8, 2.6 | 0.3, 0.3 | 94, 90 | 133, 127 |
| Before | Pointer | 6.5, 8.3 | 3.8, 4.8 | 1.7, 2.3 | 190, 235 | 314, 307 |
| Change 1 | Pointer | 5.9, 6.0 | 3.3, 3.3 | 1.6, 1.7 | 175, 180 | 260, 248 |
| Changes 1, 2 | Pointer | 5.2, 5.6 | 3.4, 3.7 | 0.9, 0.9 | 152, 169 | 240, 254 |
| Changes 1 to 3 | Pointer | 5.2, 5.6 | 3.4, 3.5 | 0.9, 0.9 | 152, 163 | 243, 245 |
| Changes 1 to 3, `hardcursor true` | Pointer | 4.4, 4.2 | 3.8, 3.5 | 0.3, 0.3 | 112, 116 | 151, 151 |

With `open -g`, idle: 12.6 and 12.7% before, 6.1 and 6.3% after (redraw
thread 6.3 and 6.4% before, 0.6 after; 259 and 264 Minstr/s before, 123
and 126 after).

The quiet compare does not engage with the pointer moving, as expected:
the guest draws the pointer into the frame. With `hardcursor true` the
host draws it and the frame stays the same, but testctl's pointer sends
no host events; with a real mouse the compare would run at every refresh
while the mouse moves, so that row is a lower bound.

Seamless mode, idle, on the 3440 by 1440 120 Hz display (the Finder
search still runs there: the rows are 13,760 bytes):

| Build | Displays | CPU, % | Main thread | Redraw thread | Minstr/s |
|---|---|---|---|---|---|
| Before | 1 | 25.6, 23.5 | 6.6, 5.4 | 18.9, 18.0 | 1638, 1629 |
| After | 1 | 5.2, 5.0 | 3.8, 3.7 | 1.3, 1.2 | 319, 324 |
| Before | 2 | 35.7 | 14.5 | 21.0 | 2370 |
| After | 2 | 11.1 | 9.5 | 1.4 | 959 |

The same, a second session later that evening, change by change (the
switches build for changes 1 to 3; "Changes 1 to 4" is the committed
code). Two runs each:

| Build | Guest | CPU, % | Main thread | Redraw thread | Minstr/s |
|---|---|---|---|---|---|
| Before | Idle | 23.0, 35.3 | 5.5, 6.5 | 17.4, 28.5 | 1630, 1543 |
| Change 1 | Idle | 21.7, 25.5 | 5.3, 5.8 | 16.3, 19.5 | 1633, 1647 |
| Changes 1, 2 | Idle | 14.8, 16.5 | 5.5, 5.7 | 9.2, 10.7 | 1430, 1430 |
| Changes 1 to 3 | Idle | 6.1, 9.2 | 4.5, 7.1 | 1.5, 1.9 | 375, 392 |
| Changes 1 to 4 | Idle | 6.4, 6.7 | 4.2, 4.7 | 2.1, 1.9 | 311, 323 |
| Before | Pointer | 32.1, 28.0 | 6.4, 6.1 | 25.4, 21.7 | 1659, 1655 |
| Change 1 | Pointer | 41.7, 27.2 | 7.2, 6.0 | 34.2, 21.0 | 1639, 1659 |
| Changes 1, 2 | Pointer | 15.7, 19.1 | 5.8, 6.7 | 9.7, 12.1 | 1455, 1455 |
| Changes 1 to 3 | Pointer | 7.2, 9.2 | 5.5, 7.1 | 1.4, 1.8 | 402, 395 |
| Changes 1 to 4 | Pointer | 8.0, 7.7 | 5.9, 5.4 | 1.8, 2.0 | 348, 342 |
| Before | Idle, 2 displays | 45.1, 33.4 | 14.3, 13.3 | 30.6, 20.0 | 2290, 2290 |
| Changes 1 to 4 | Idle, 2 displays | 13.6, 12.0 | 11.1, 9.8 | 2.3, 2.1 | 855, 842 |
| Before, `frameskip 8` | Idle | 7.1, 8.4 | 4.6, 5.4 | 2.4, 2.8 | 410, 413 |

- Change 1 does nothing here: this display's rows are wide, so the
  Finder search still runs.
- In seamless mode the host draws the pointer, so the frame stays the
  same while it moves, and testctl's pointer sends no host events. The
  pointer rows are therefore close to the idle ones; with a real mouse
  the compare runs at every refresh while it moves, as in the "Changes
  1, 2" row.
- The committed code at `frameskip 1` now takes fewer instructions than
  the old code at `frameskip 8`.
- CPU time follows the cores the threads land on, which move with
  what else runs on the Mac (other emulators ran during both sessions,
  load average 6 to 42). Instructions a second are steadier: compare
  those. The 41.7% (change 1, pointer) took the same instructions as
  its pair at 27.2%.
- The second display costs about 500 to 650 Minstr/s and 5 to 9 points
  of main-thread time, before and after alike.

The second display's row compare is not where that time goes.
A 5 s `sample` of the committed code, two displays, idle (8.0% that
run; main thread 6.6, redraw thread 1.3) put it at about 0.6% of a core
(18 of 3157 main-thread samples), which fits a 15 Hz compare of one
frame. The main thread's busy samples were otherwise the guest's own
code (44) and the JIT compiling (34), the Finder search (8; it runs
with one display too), and 25 samples waiting on the window server for
the host window order (`seamless_window_ranks`, ten times a second).
The main thread was busy 4.2% of those 5 s, less than its 6.6% over
the 30 s measured, so the sample caught a quiet stretch. Where the rest
of the second display's cost goes is not pinned down.

**The second display again, with the ranks back-off (2026-12-11, 05:10
to 05:14; under load and provisional, load 6 to 16).** Seamless mode,
the guest idle, 25 s each after 15 s to settle, one and two displays in
turn (one, two, one, two), each followed by a 5 s `sample`. Every run
had a load above 8 at one end or both, and none was rerun. The two runs
of each kind agree within 0.2 points of CPU. The timed figures are means of the stats lines from
25 s on:

| | 1 display | 2 displays |
|---|---|---|
| Emulator CPU, % of a core | 9.5, 9.3 | 15.1, 14.9 |
| Emulation thread, % | 6.3, 6.1 | 12.1, 12.0 |
| Redraw thread, % | 3.0, 3.0 | 2.8, 2.7 |
| Minstr/s | 308, 311 | 941, 964 |
| `vbl`, ms a second | 14.3, 14.0 | 29.7, 28.9 |
| `vblservice`, ms a second | 12.4, 11.9 | 12.8, 11.4 |

- **What the timers place:** 15 ms a second, 1.5 of the second
  display's 5.7 points. That time is in `VideoVBL()` but outside the
  VBL services.
  - The samples put it in `seamless_host_frame()`, comparing the second
    display into the canvas. That function takes 18 and 23 of about
    2775 emulation-thread samples with two displays, against 1 with
    one; `memcmp` is 15 and 21 of those.
  - That comes to about 7 ms a second, half the timed figure. The
    samples see the thread at half its measured time throughout
    (below).
- **The VBL services:** the guest's VBL services and the Finder search,
  both inside `vblservice`, cost the same with one display or two.
  - The samples do show more of the search's `memchr` with two displays:
    24 and 29 samples, against 9 and 14.
  - The `vblservice` timer does not show that rise.
- **The rest,** about 4 points and most of the extra 640 Minstr/s, shows
  in neither.
  - The samples come in the 5 s after the measured 25 s.
  - In them the emulation thread is busy in 5.8% of the samples with two
    displays, and 3.5 to 4.6% with one: half its measured time.
  - So either the cost does not show in user stacks, or it falls off
    after the first minute.
  - A longer run, sampled during the measurement, would tell which.
- **The window order:** the ranks reads, 25 samples in the earlier
  sample, now come 0.8 times a second with one display or two.

The committed code in window mode, without the switches: idle 3.3, 4.1
and 2.9% (redraw thread 0.3 to 0.4, 125 to 133 Minstr/s). Pointer 9.7
and 7.7% (redraw thread 1.9 and 1.3, 244 and 257 Minstr/s) against
13.1 and 10.2% before (redraw thread 4.6 and 3.2, 303 and 318 Minstr/s),
in the second session.

The Quake III demo (window mode, `jit true`, `opengl true`; fps, with
the load average and the redraw thread's share of a core):

| `frameskip` | Before | After |
|---|---|---|
| 1 | 51.4 (load 19, redraw 2.0%) | 51.9 (load 26, 1.1%); 51.5 (load 12, the scratch check build) |
| 2 | 52.5 (load 14, 1.0%) | 52.3 (load 11, 0.8%) |
| 8 | 53.1 (load 24, 0.3%); 54.8 (load 16, 0.3%) | 48.7 (load 54, 0.4%); 53.8 (load 13, 0.3%) |

The second runs at 8 went in the other order (after, then before). The
"after" runs at 1 are the build with the switches off and the scratch
check build, not the committed binary (the same code in window mode).
`frameskip 2` and "before" at 1 have one run each.

- **The changes:** before and after differ by less than runs of one
  build do.
- **`frameskip` itself:** leaving out the run at load 54, the demo gives
  51.4 to 51.9 fps at 1, 52.3 to 52.5 at 2 and 53.1 to 54.8 at 8. The
  ranges do not overlap and the order holds at similar loads, so
  `frameskip 1` costs the demo about 2 fps (4%) against 8, and the
  changes here do not move that.
- **Where the 2 fps goes (a guess):** the redraw thread takes at most 2%
  of another core, too little to explain it. More likely it is the
  upload and present of each changed frame on the emulation thread,
  which `frameskip 8` does an eighth as often. (Measured in the next
  section: it is.)

The demo changes every frame, so the quiet compare never engages during
it. The stale-region check (below) also ran through the demo: 76
checks, none stale, 2,655 presents.

**Why `frameskip 1` costs the Quake demo 2 fps (2026-12-10).**

*Set-up.*
- **Build:** branch `frame-present` with `SS_FRAME_STATS=1`, which
  prints, every 5 seconds, counts and times for each step of showing a
  frame.
- **Prefs:** window mode at 1024×768, `jit true`, `opengl true`.
- **Runs:** four demo runs with the counters, two at `frameskip 1` and
  two at 8, plus a 10-second `sample` of each.
- **Under load:** other agents' VMs and builds ran at the same time, at
  load averages of 14 to 84. These runs' fps (42.6 to 53.0) and times
  do not show a 4% effect; the counts, and how a frame's time divides
  between its steps, hold up better.
- **Still to do:** the quiet reruns (load 4 or less).

*What `frameskip` changes.* Per second during the demo, as the mean of
the 5-second lines; the range covers the two runs:

| | `frameskip 1` | `frameskip 8` |
|---|---|---|
| GL pictures written into the guest frame | 37.6–40.6 | 41.5–42.2 |
| Compares (redraw thread) | 60 | 6.8–7.6 |
| Presents (upload and `SDL_RenderPresent`) | 34.9–37.2 | 6.3–7.6 |
| Bytes uploaded | 108–114 MB | 19–24 MB |
| Time in presents (under load) | 36–37 ms | 6–8 ms |
| Time in `VideoVBL()` (under load) | 39–40 ms | 8–10 ms |
| GL pictures never shown | 3.3–4.3 | 35 |
| Compares that overlap a GL write | 2.2–2.8 | 0.4–1.4 |

*What it shows.*
- **The upload:**
  - Each present uploads about 3 MB, nearly the whole 1024×768 frame:
    the demo redraws every pixel, and the upload covers the compare's
    bounding box.
  - The emulation thread does the upload and the present, in
    `VideoVBL()` → `present_sdl_video()`; the redraw thread only
    compares.
  - Nothing waits on the update mutex (0 µs).
- **One present (under load):** 0.97 to 1.08 ms at either setting:
  - `SDL_LockTexture`: 66–92 µs;
  - the byte-swapping copy into the locked texture: 650–750 µs;
  - `SDL_UnlockTexture`: 77–96 µs;
  - `SDL_RenderPresent`: 123–169 µs.
- **The samples agree:** of the main thread's samples,
  `present_sdl_video` takes 3.5–3.7% at 1 against 1.0–1.1% at 8, and
  `SDL_PumpEvents` 0.9–1.6% against 0.4–0.8%.
- **The cause:** `frameskip 1` adds about 30 ms a second to the
  emulation thread, 3% of it, with the same work per present.
  - That fits the 4% gap: 51.4–51.9 fps against 53.1–54.8.
  - `frameskip 2`, about 30 presents a second, falls between them, at
    52.3–52.5.
  - The redraw thread's compares (26–45 ms a second at 1) run on
    another core and do not hold the guest back.
- **The OpenGL path costs more, at either setting:** reading each GL
  frame back takes 71–83 ms a second, and writing it into the guest
  frame 36–44 ms. Together that is 11–13% of the emulation thread, four
  times what `frameskip 1` adds.
- **Pictures that tear or never show:**
  - The GL swap writes into the guest frame on the emulation thread,
    and the redraw thread compares at its own tick.
  - At 1, 2.2–2.8 compares a second (6–8% of presents) overlap a write,
    so that present shows parts of two pictures.
  - Another 3–4 pictures a second never show: two came between
    compares.

*Why the copy is slow.* 3 MB in 700 µs is about 4.5 GB/s. A scratch
test program (not committed) runs the same loop:
- **Its set-up:** SDL 3.4.22 from Homebrew, the Metal renderer, a hidden
  1024×768 window, 240 frames. Load 13 to 14, so only its ratios count.
- **Fresh memory at each lock:** `SDL_LockTexture` gives the copy new
  memory every frame, which costs 192 page faults a frame, one for each
  16 KB page of the 3 MB.
- **A buffer kept between frames:** the copy takes no faults, and
  125 µs against 360 µs.
- **The other upload paths:**
  - `SDL_UpdateTexture` from the kept buffer moves the faults into SDL:
    194 a frame, 714 µs.
  - SDL's `gpu` renderer takes them at unlock: 192 a frame, 755 µs.
- **So:** the swap loop is fast (about 25 GB/s into kept memory). Most
  of the cost is page faults on new memory, and every SDL path tried
  pays them.

*Fixes, by expected gain and risk.* Fixes 1 and 2 are made (2026-12-11);
see "Fix 1 and fix 2, made" below. Fixes 3 and 4 are the user's call.

**The user's decision (2026-12-11):** fixes 3 and 4 stay undone for now.
- They wait until three pull requests are merged:
  - #1, this branch;
  - #4, `jit-perf` (Quake +65%);
  - #9, `macos86`'s OpenGL merge (Quake +11%), which changes the same
    `opengl.cpp` as fix 4.
- Then Quake is timed again.
- Fix 3 is then judged on what its 2 fps still mean by then.

1. **Write into memory that stays.**
   - Small to medium; low risk.
   - How: create the texture from an IOSurface-backed `CVPixelBuffer`
     (`SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER`) and write
     into it directly. Use two in turn, so that the GPU never reads one
     while it is being written.
   - Gain: most of the 0.5 to 0.6 ms a present, 20 to 25 ms a second at
     `frameskip 1`, so most of the 2 fps. Every other present gains
     too: window and seamless mode, idle or not.
   - SDL's Metal renderer takes a BGRA pixel buffer for an ARGB8888
     texture (checked 2026-12-11).
   - Only for macOS; other hosts keep the present path.
2. **Skip a compare while a write is going on.**
   - Small; low risk.
   - How: `frame_write_seq` is odd during a write, so the compare can
     wait for the next tick.
   - Gain: removes the 2 to 3 torn presents a second. No speed gain.
3. **Present from the redraw thread.**
   - Medium to large; medium risk. The user's call.
   - Gain: takes the whole millisecond a present off the emulation
     thread, which is the 2 fps plus the 1% that `frameskip 8` still
     costs.
   - Cost: SDL's renderer is used from one thread, so the window code,
     mode changes and seamless mode would have to move with it or take
     a lock.
4. **Show the GL picture on the window without reading it back.**
   - Large; high risk.
   - Gain: saves the read-back, the write and the upload, 11 to 13% of
     the emulation thread in this demo.
   - Risk: QuickDraw drawn over GL, seamless mode's masks, and anything
     that reads the guest frame (`shot`, the guest's own screenshots)
     rely on the picture being there.
- **Not worth doing:**
  - A NEON byte swap: the loop already copies at 25 GB/s into kept
    memory.
  - A texture format that needs no swap: Metal has none for the guest's
    A, R, G, B byte order, and SDL's renderer has no shader to swap in.
  - Fewer presents while GL draws: that is `frameskip 2` by another
    name.

*Not settled yet:* quiet timing. The runs under "Timing, under load and
provisional" below had a load of 4 to 8; they want repeating at load 3
or less.

Instructions per frame varied from 162 to 204 million between runs at
the same setting, so they are not used here.

**Fix 1 and fix 2, made (2026-12-11).**

*Fix 1: the frame goes to the GPU through pixel buffers kept between
presents.*
- **How:** on macOS with SDL's Metal renderer, the window's texture is
  made from an IOSurface-backed `CVPixelBuffer`
  (`SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER`).
  - There are two, used in turn, so that a buffer is not written while
    the GPU may still read it.
  - A present writes the byte-swapped rectangle straight into the buffer
    the GPU did not draw last, together with the rectangle the other
    buffer got the time before, so each buffer is whole.
  - A new buffer, at start or after a mode change, gets the whole frame.
- **Falls back to `SDL_LockTexture`:** with `SS_FRAME_TEXTURE=lock`, with
  a renderer other than Metal, or if the buffers cannot be made. Other
  hosts keep the old path.
- **`SS_FRAME_TEXTURE=check`:**
  - At each upload it compares the buffer with the guest frame, and with
    what the old path would have shown.
  - "Stale" pixels changed in the guest after the compare, and the old
    path shows them late too. "Wrong" pixels differ from both: they
    would be a fault.
  - Presents during an OpenGL or RAVE write are left out.
  - In window mode it also reads back what the renderer drew
    (`SDL_RenderReadPixels`), every 5 seconds.
- **The end-to-end check:** `screencapture -x -o -l` on the emulator's
  own window failed ("could not create image from window"), although the
  session has the Screen Recording permission. The read-back above
  stands in for it. No privacy setting was changed.
- **Gates,** all with `check`, under load (6 to 22):
  - window mode, Millions, 1024×768: wrong 0; stale only while the guest
    draws; read-back 0 pixels differ;
  - Thousands: stale 0, wrong 0, read-back 0;
  - a mode change while running, 1024×768 to 1000×700, whose rows are
    padded (4032 bytes for 4000): wrong 0, read-back 0;
  - seamless mode, one display at 3440×1430: stale and wrong 0;
    `hostcheck.py` ok with one window and with two; the guest desktop
    (`desktop on` and `off`, as Ctrl-F2 does) shows and goes;
  - the same steps with `lock` and with the buffers, `shot` at each:
    the pictures are the same apart from the menu-bar clock and icons
    drawn while the guest started;
  - the Quake demo: runs to the end.
- **Page faults:** about 0.1 per upload, against 192 with
  `SDL_LockTexture` (`upload-faults` in `SS_FRAME_STATS`).
- **A present** in the Quake demo at `frameskip 1`: about 0.46 to 0.5 ms
  (the copy into the buffer 0.28 to 0.3 ms), against about 1 ms with
  `SDL_LockTexture`. Under load, so only roughly.
- **Timing, under load and provisional (2026-12-11, 03:10 to 03:35).**
  The shared timing lock was held, but the 1-minute load never came
  down to 3 (Spotlight indexing, WebKit): it was 4 to 8 at each demo's
  start and end, so no run was repeated. Only the ratios count.
  - The Quake demo, window mode, fix 1 and `SS_FRAME_TEXTURE=lock` in
    turn, three rounds at `frameskip` 1 and at 8, then one pair in
    seamless mode (one display, 3440×1430):

    The 1-minute load is given at the demo's start and end, in that
    order (the runs alternated in this order, top to bottom):

    | | Fix 1, fps (load) | `lock`, fps (load) | Ratio |
    |---|---|---|---|
    | `frameskip 1`, round a | 52.8 (7.5, 6.7) | 51.5 (6.9, 7.8) | 1.025 |
    | `frameskip 8`, round a | 53.6 (6.2, 7.2) | 54.6 (5.4, 5.0) | 0.982 |
    | `frameskip 1`, round b | 53.0 (6.7, 5.4) | 52.4 (4.7, 4.7) | 1.011 |
    | `frameskip 8`, round b | 54.7 (4.4, 4.0) | 54.5 (5.8, 5.2) | 1.004 |
    | `frameskip 1`, round c | 52.9 (5.0, 5.4) | 52.4 (5.2, 4.8) | 1.010 |
    | `frameskip 8`, round c | 54.6 (7.4, 6.3) | 54.2 (5.7, 6.4) | 1.007 |
    | Seamless, `frameskip 1` | 41.1 (6.1, 5.6) | 40.7 (5.8, 5.3) | 1.010 |

    Mean ratios: 1.015 at `frameskip 1`, 0.998 at 8. The two ratios
    furthest from the rest (1.025 and 0.982) come from round a, the
    round with the highest loads.

  - A present at `frameskip 1`: 465 to 487 µs, against 759 to 806 µs;
    the copy 280 to 295 µs against 512 to 523 µs, and no 60 to 90 µs
    each to lock and unlock. The emulation thread spends 17.5 to 18.5 ms
    a second presenting, against 28.4 to 30.7. Page faults 0.0 an
    upload, against 190.
  - Seamless mode: an upload 1.24 ms against 1.49 ms, page faults 1.1
    against 220. A present there takes 5.4 ms either way, of which the
    upload is the smaller part.
  - So fix 1 gains about 1.5% at `frameskip 1` (0.8 fps), and nothing
    measurable at 8, where presents are rare. The gap between
    `frameskip` 1 and 8 narrows from 2.3 fps to 1.4. The estimate above
    was most of the 2 fps; the saving is 0.3 ms a present, not 0.5 to
    0.6, because the old present here took 0.8 ms rather than 1.

*Fix 2: no compare while OpenGL or RAVE writes a picture.*
- **How (a27372fa):** when the redraw thread's tick finds
  `frame_write_seq` odd, it leaves the compare to the next tick.
  `SS_FRAME_STATS` counts those as `compares-deferred`.
- **Measured:** the Quake demo, window mode, `frameskip 1`, with
  `SS_FRAME_STATS=1`, fix 1 alone and fix 1 with fix 2 in turn, two runs
  each. Load 6 to 27, so the counts hold better than the times. Means of
  the 5-second lines inside the demo:

  | | Fix 1 | Fix 1 and 2 |
  |---|---|---|
  | Torn compares a second | 2.7, 3.1 | 0.40, 0.35 |
  | Compares put off a second | – | 2.4, 2.05 |
  | Write-to-compare, mean | 9.2, 9.4 ms | 9.8, 9.4 ms |
  | Write-to-compare, largest in a 5-second line | 25.1, 24.7 ms | 50.0, 45.2 ms |
  | GL pictures never shown, a second | 7.5, 9.7 | 9.3, 10.7 |
  | fps (under load) | 50.5, 52.1 | 51.5, 52.1 |

- **What it shows:**
  - Seven torn compares in eight go. The rest are writes that begin
    during a compare, which the check before it cannot see.
  - The mean delay from a write to its compare is the same, but the
    largest doubles: a compare put off can find the next write going on
    at the next tick too, and wait another 17 ms. A program writing in
    step with the redraw thread's ticks could hold the compare back over
    and over.
- **So the compare now waits for the write to end** (fc783ee8): up
  to 4 ms, polling every 0.1 ms, which covers a write of about 1 ms; only
  past that does it leave the compare to the next tick.
  - *Who waits for whom:* the redraw thread waits. The writes are
    OpenGL's swap (`opengl.cpp`) and RAVE's present (`rave.cpp`), both on
    the emulation thread, called by the guest. Between
    `VideoFrameWriteBegin()` and `End()` each is a plain copy loop that
    takes no lock and calls nothing, so it cannot be waiting for the
    redraw thread. The emulation thread never waits here.
  - `SS_FRAME_STATS` gives `compares-waited` with the mean wait,
    `compares-deferred` (now the waits that reached 4 ms) and
    `wait-max`.
  - *Measured,* the same demo, four runs, under load (6 to 14): a wait
    at 1.9 to 2.8 compares a second, 0.56 ms on average, the longest
    2.4 ms; none reached 4 ms, so no compare was put off. The largest
    write-to-compare delay is back to 24 to 25 ms (fix 1 alone: 25), and
    torn compares stay at 0.2 to 0.47 a second (fix 1 alone: 2.7 to
    3.1). The first two runs had the wait without its timing.

**Stale regions.** A scratch build (not committed) kept a copy of the
guest pixels each present uploads to the texture. Each time the compare
had found the frame the same 10 times in a row, it looked at every row
the compare holds as sent (the frame equal to the compare's copy) and
checked it against what was uploaded; a row that differed at two checks
in a row was reported as stale.

- Window mode: a Finder window opened, dragged twice (once held for
  1.5 s across three points), two menus opened and closed, 150 pointer
  moves. 85 checks, none stale.
- Seamless mode, one display, the same steps: 107 checks, none stale.
  `hostcheck.py` found the host windows where the guest's are after
  each drag and after the menu (apart from a window of another
  emulator running on the Mac at the time).
- The check ends at the texture. Comparing the host windows' pixels
  with the guest frame (`hostcheck.pixel_check`) needs the Screen
  Recording permission, which the test session did not have.
- RAVE (`present` in rave.cpp) and OpenGL (the swap in opengl.cpp) write
  their pictures into the guest frame, so the same compare finds them.

**OpenGL pictures at the VBL, for the merge with branch `macos86`
(2026-12-10).** On that branch `VideoVBL()` calls `GLVBL()` after the
`emerg_quit` check, and `GLVBL()` can write a deferred GL picture into
the guest frame on the emulation thread.

- The compare reads the whole frame against its copy, with no dirty
  tracking and no hash, so it finds those writes as it finds any other.
- `VideoVBL()` runs only for the 60 Hz tick (`INTFLAG_VIA`), so the
  seamless trigger (change 4) does not hold it back. That trigger calls
  `VideoHostPresentPending()`, which presents and nothing else.
- `GLVBL()` runs before `present_sdl_video()`, whose rectangle the redraw
  thread computed earlier. A picture written there goes out after the
  compare that finds it: at the next VBL, or in seamless mode at the
  redraw thread's trigger, as on main.
- One delay is new. After a quiet spell (15 compares with no change and
  no input: 250 ms in window mode, 125 ms at 120 Hz), the next compare
  can be up to 67 ms away, so the first picture after a pause can be up
  to 67 ms late. The pictures after it come at full rate.
- To remove it at the merge: have the GL delivery (and RAVE's `present`)
  bump an atomic counter that `QuietCompare::due()` checks, as it checks
  `host_input_count`. Not tried with the macos86 code.
- Done on this branch, for the GL code on main (2026-12-10):
  - `VideoFrameWriteBegin()` and `VideoFrameWriteEnd()` (video.h)
    bracket each picture written into the guest frame: the swap in
    opengl.cpp's `present()`, and RAVE's `present()`.
  - The pair bumps `frame_write_seq`, which `QuietCompare::due()`
    checks, so the compare after a write is at full rate.
  - `SS_FRAME_STATS=1` reports the delay from a write's end to the
    compare after it (`write-to-compare`).
  - *Measured, under load and provisional (2026-12-11, 05:15 to 05:17;
    load 7 to 14):* the Quake III demo's menu, window mode, `frameskip
    1`, held to one picture a second with `com_maxfps 1` typed into its
    console. Each picture then comes after a second with no change, when
    the compare has backed off.
    - Over ten 5-second lines: one write a second, each one a change the
      compare found. From write to compare took 8.3 to 11.9 ms on
      average, at most 15.0 ms. No compare waited or was put off.
    - The back-off did engage between pictures: 25 compares a second
      against 60 refreshes. That is about 15 at full rate after each
      change, then 15 a second for the rest of the second. Before the
      command the compares ran at all 60.
    - Before the console command, at about 90 pictures a second: 10.3
      to 10.5 ms on average, at most 22 to 23 ms.
    - So the quiet compare's 67 ms does not reach the first picture
      after a pause.
- **At the merge with macos86:**
  - wrap that branch's two writes in the same pair:
    `gl_pixels::put` in `put_picture()`, and `gl_pixels::merge` in
    `deliver()`, which `GLVBL()` calls;
  - wrap its `ContextRead` calls in `VideoStatsNow()` and
    `VideoStatsGLRead()`.

  In video_sdl3.cpp the two branches meet only at `VideoVBL()` (the
  `GLVBL()` call), and at these timers.

**Not done:**

- Vsync and presenting from the redraw thread: the present runs on the
  emulation thread, from the guest's VBL. Moving it is a larger change
  with little to gain at idle. The present is where `frameskip 1` costs
  the Quake demo its 2 fps against 8: see "Why `frameskip 1` costs the
  Quake demo 2 fps" above.
- Not measured: wakeups per thread (only per process), the stale-region
  check on the second display (whose compare changed too), and tearing.
  The upload path and its locking are unchanged, so tearing should not
  have changed either; that is reasoning, not a result.
- Fewer wakeups: the redraw thread's timer also reads host events, and
  the 60 Hz tick is the guest's time base. 123 wakeups a second cost
  next to nothing.
- VOSF: off on macOS (the macOS config headers leave `ENABLE_VOSF`
  undefined) and off by default in upstream's Unix configure since 2020.
- `hardcursor true` as the default in window mode: it takes the pointer
  out of the frame, but changes how the pointer looks and behaves. The
  user's call.
- The JIT's compiles with the guest idle: a lead for the JIT work.
- Seamless mode asks the window server for the order of the host
  windows (`seamless_window_ranks`, from `HostFrame`) at every sixth
  tick, ten times a second, idle or not, to notice the user raising one.
  The wait shows in the sample above; the window server's own time for
  it is not in these figures.
  - **First figures (2026-12-10, seamless mode, one display, idle):**
    taken with `SS_FRAME_STATS=1` at load 9 to 11, so the times are
    under load.
    - The ranks read ran 8.6–8.8 times a second, at 0.5–0.9 ms each:
      4.6–7.5 ms a second on the emulation thread.
    - The event pump ran 55–59 times a second, at 44–68 µs each: 2.5–3.8
      ms a second.
    - The emulation thread as a whole used 3.7% of a core, so the ranks
      read is about a sixth of its idle time.
  - **What a back-off would have to keep:** the read also puts the
    guest's order back after a host raise. Reading less often while no
    host events come in, and at full rate again on any host event or
    activation, would keep that.
  - **The back-off, made (2026-12-11):** after 10 reads in a row find
    the host order as arranged, with no batch of host events, no change
    of activation and no restack in between, the read comes every 60
    ticks instead of every 6. Any of those brings back every 6. (Since
    later that day, after 10 seconds of such reads: see "The quiet
    threshold" below.)
    `VideoHostInputCount()` in video_sdl3.cpp gives the count of host
    event batches.
  - **Measured, under load and provisional (2026-12-11, 03:34 to
    03:39):** seamless mode, one display, the guest idle, 25 s each after
    15 s to settle, with `SS_FRAME_STATS=1`. Three pairs, before (fix 2's
    build) and after the back-off in turn; load 4 to 7.

    | | Before | After |
    |---|---|---|
    | Ranks reads a second | 8.1, 8.1, 7.9 | 0.8, 0.8, 0.8 |
    | Their time, ms a second | 2.04, 2.04, 1.97 | 0.20, 0.22, 0.19 |
    | Emulator CPU, % of a core | 8.5, 9.1, 8.7 | 8.7, 8.3, 8.8 |
    | Emulation thread, % | 5.7, 6.1, 5.9 | 5.7, 5.5, 5.9 |

    - The ranks figures are the means of the 5-second lines after the
      first one in seamless mode. In that first line the back-off has
      not yet engaged (2.4 to 2.6 reads a second); from the next on it
      holds, with no host input.
    - The reads come every 6 and every 60 ticks of `HostFrame`, which
      runs from the guest's VBL: about 49 times a second here, not 60
      (the `vbl` figure). So 8.1 and 0.8 reads a second, not 10 and 1.
    - At this load a read took about 0.25 ms, not the 0.5 to 0.9 ms of
      the first figures.
    - So it saves about 1.8 ms a second, 0.2% of a core: below the noise
      of the totals here. The window server's own time for the reads,
      not counted above, falls with them.
  - **Back to the full rate, under load (2026-12-11, 05:13 to 05:19;
    load 8 to 16; counts, so the load matters less):** two boots of a
    clean 9.0.4 disk,
    seamless mode, one display. testctl keys and pointer moves came 15 s
    apart once the back-off held (0.8 reads a second).
    - A new guest window brought the full rate back. Typing M and Cmd-O
      at the Finder opened the desktop's Mail alias. That put up an
      alert about Internet set-up, seen in a shot of the guest screen.
      The host window for it is inferred from the reset, not checked.
      - That 5-second line had 2.8 reads a second: about the 10 at full
        rate, then the slow ones.
      - The line after it was back at 0.8.
    - These left it at 0.8, as they should:
      - Cmd-W with only that modal alert up;
      - Cmd-N and Cmd-W with no Finder window (Cmd-N makes a folder on
        the hidden desktop);
      - twenty testctl pointer moves. testctl input goes to the guest
        without host events, so it does not count as host input.
    - Not tried: real host input (mouse, keyboard, activation), which
      agents must not post here. The code resets on any batch of host
      events (`VideoHostInputCount()`) and on any change of activation.
  - **The pump** already runs only about as often as the guest's
    interrupts, and backing it off would add input latency.

**The quiet threshold: 10 seconds (the owner's decision, 2026-12-11).**
The user found the PR #1 build "kind of micro-stuttery" by hand; the mode
and what was moving were not noted. A suspect was the quiet compare
(change 3 above). After a quarter of a second with nothing new, a change
the guest made on its own could reach the host up to 67 ms late, so
motion that stopped and started again would come in fits.

The owner decided, whatever the timing showed, that the slow-down should
start only after 10 seconds with no host input and no frame change:

- **The quiet compare,** for the main display and the extra displays:
  10 seconds with no host event batch, no OpenGL or RAVE picture written
  and no change found, then 15 compares a second.
- **The window-order back-off** (seamless mode): 10 seconds of reads
  finding the order as arranged, with no host event batch, activation
  change or restack, then a read every 60 ticks.
  - There was no reason to keep this one short: its saving, 0.2% of a
    core, is below the noise.
- **Unchanged:** any change found, host event batch, picture write,
  activation change, restack or changed order brings back the full rate
  at once.

**The pacing measurement (2026-12-11, provisional, under load).** It
compared three builds:

- main (fabd8e3f);
- the PR as the user tried it, before the 10 s change;
- the PR with the 10 s rule (779e34bd), "the 10 s build" below.

Each was a scratch Release build with a pacing log (not committed). Every
run was one background VM on a fresh clone of a clean 9.0.4 disk, with
JIT, RAVE and OpenGL on and no GL program running.

- **What moved:**
  - A thread in the emulator wrote an 8 by 8 marker into the guest frame
    60 times a second. It came in 2-second bursts after pauses of 0.5, 1,
    3 and 11 seconds, three times each, after a first wait of 12 seconds.
    The guest drew nothing, and no host input came: motion the guest
    makes on its own, as in a game or an animation.
  - Then testctl pointer moves at 60 a second. These are guest input,
    not host events.
- **Onset:** from a burst's first write to the first present that shows
  any of it. Window mode, 1024×768, 32-bit; 08:55 to 09:13; load 5 to 8,
  with peaks of 16 and 22 in the a runs of the PR before the change and
  of the 10 s build. Average/maximum in ms, with the bursts counted. A
  burst is "quiet" when the compares just before it were about 67 ms
  apart rather than 17.

  | Build | Full-rate compare | Quiet compare |
  |---|---|---|
  | main, a and b | 22/41 (12), 16/25 (12) | none |
  | PR before the change, a and b | none | 52/92 (12), 51/112 (12) |
  | 10 s build, a and b | 16/32 (9), 21/31 (9) | 84/90 (3), 61/119 (3) |

  - The PR as the user tried it was quiet at the start of every burst,
    even after half a second.
  - The 10 s build was quiet only after the 11 and 12 second pauses, as
    the owner's rule intends.
  - Under this load the quiet compares came 67 to 85 ms apart, not 67.
- **Cause:** the quiet compare at a quarter of a second. Motion that
  starts on its own after a short pause reached the screen 51 to 52 ms
  after its first write on average, at most 112 ms, against 16 to 22 ms
  (at most 41) in main.
  - That this is what the user saw by hand is inferred, not checked: their
    mode and what moved were not noted.
  - Host input brought the full rate back, so a real mouse alone would
    not meet the delay. The guest's own motion after any quarter-second
    lull would.
- **The same in all three builds** (within the run-to-run spread):
  - **Once moving,** write to present: median 6.7 to 8.3 ms, p99 17 to
    19 ms, maximum 27 to 43 ms. 24 to 32% of the 1440 writes were never
    shown, because a newer one came before the next present.
  - **The present rate** is a separate fault, and main has it too.
    - VideoVBL, which presents in window mode, ran 48 to 55 times a
      second.
    - Its intervals: median 17 ms, p95 33 to 35 ms, and 10 to 25% over
      25 ms. About one present in five skipped a 60 Hz slot.
    - So 30 to 40% of the intervals between shown pictures were over
      25 ms in every build: 304 to 400 of about 1000.
    - The redraw thread's ticks stayed at 60 a second (p99 21 to 23 ms).
      That rules out timer throttling and App Nap for these background
      runs.
  - **The kept IOSurface buffers (fix 1):**
    - the upload lock: p99 at most 0.3 ms, maximum 1.9 ms in the PR
      builds (main's SDL_LockTexture: p99 0.3, maximum 4.9);
    - SDL_RenderPresent: p99 at most 0.6 ms, maximum 5.5 ms;
    - the whole present: p99 at most 1.0 ms;
    - no present blocked.
  - **Occlusion:** the window was never reported occluded.
  - **Pointer,** move to present: median 11.7 to 14.4 ms, p99 47 to 56
    ms.
  - **The first move of each pointer burst** took 37 to 63 ms on average.
    This is the guest's own response, and it is too noisy to separate
    the builds.
- **Seamless mode, every host window held back** (09:17 to 09:28, load 5
  to 7, the same order of builds, one display at 3440×1440).
  - The marker was written into the content of About This Computer, opened
    from the Apple menu with testctl.
  - The figures are when the host window's texture got the marker
    (SDL_UpdateTexture and RenderPresent). They are not when the
    compositor showed it: the windows were never on screen.
  - Onset, average/maximum in ms (bursts):

    | Build | Full-rate compare | Quiet compare |
    |---|---|---|
    | main, a and b | 15/26 (12), 17/28 (12) | none |
    | PR before the change, a and b | none | 45/78 (12), 52/75 (12) |
    | 10 s build, a and b | 14/23 (10), 13/27 (11) | 68/72 (2), 64/64 (1) |

  - **Once moving,** in all builds:
    - write to present: median 7.4 to 8.9 ms, p99 17 to 21 ms;
    - 21 to 25% of the intervals between shown pictures over 25 ms, and
      1% over 40 ms;
    - the whole present (with the host windows' refresh): p99 3.7 to 6.8
      ms, maximum 15 to 17.5 ms, main included.
  - **The window-order back-off:**
    - A read costs about 0.25 ms on the main thread: 2 ms a second at 8
      reads a second, measured above.
    - Coming back to the full rate costs that much per read, nothing that
      could hold a picture back.
  - **The builds for these runs** carried scratch changes, the same in
    all three:
    - the `debug space` switch from the seamless-fixes branch
      (7ccf5230), as an uncommitted patch. One line of it, in
      `restack()`, was applied by hand, because the hunk did not apply to
      this branch;
    - a start-up switch in the environment that turns on `debug space`
      and `debug nooverlay` at launch, and creates the main window
      hidden;
    - the pacing log.

    A watcher listed the VM's on-screen windows every 50 ms from launch,
    ready to stop it. It saw none in any run.
- **Idle CPU with the 10 s rule** (09:28 to 09:40, load 4 to 9).
  - Each run: boot, a 20 s settle, then 60 s measured. The order was
    main, 10 s build, 10 s build, main, in each mode.
  - Window mode ran with JIT on and RAVE, OpenGL and sound off (the
    older bench script). Seamless mode (held, 3440×1440) had all four
    on.

  | | main, a and b | 10 s build, a and b |
  |---|---|---|
  | Window: the process | 8.7%, 5.0% | 4.6%, 5.5% |
  | Window: instructions | 254, 259 M/s | 127, 130 M/s |
  | Window: the redraw thread | 4.1%, 2.0% | 0.7%, 0.7% |
  | Seamless held: the process | 35.8%, 33.2% | 10.7%, 11.2% |
  | Seamless held: the redraw thread | 27.5%, 25.3% | 4.3%, 4.6% |

  - **Window CPU is unsteady:** main's percentage moved with the cores
    it ran on (23% and 69% of its time on performance cores).
    Instructions retired are steadier.
  - **One full-rate stretch per measurement:** each 60 s held one change
    (probably the menu-bar clock), then 10 s at the full rate, about a
    fifth of the measurement.
  - **In the quiet stretches,** window mode:
    - compares: 13 a second;
    - the refresh thread: 5.5 to 8.8 ms a second (25 to 31 at the full
      rate).
  - **In the quiet stretches,** seamless mode:
    - compares: 14 a second (120 at the full rate, as the seamless
      redraw runs 120 times a second);
    - the refresh: 20 to 47 ms a second (165 to 280 at the full rate);
    - window-order reads: 0.6 to 1.0 a second from 10 s after the last
      new window (6 to 8 before).
  - **What the 10 s rule gives up** (inferred from earlier runs, not
    measured): a screen that changes on its own at least every 10 s (a
    blinking insertion point, a clock showing seconds, an animation)
    keeps the compare at the full rate, as on main. Changes 1 and 2 (the
    Finder search and the line compare) then give the saving, and in
    seamless mode change 4 too. In the change-by-change runs of
    2026-12-10 (the tables above, "Changes 1, 2" against "Changes 1 to
    3"):
    - seamless mode at 120 Hz, 3440×1440, idle: 14.8 and 16.5% of a
      core, against 6.1 and 9.2% with the quiet compare and 23.0 and
      35.3% before;
    - window mode, idle: the redraw thread at 0.9 and 1.2% against 0.3%,
      and 201 to 203 Minstr/s against 127 to 133.
- **Not covered:** the bounded wait for an OpenGL or RAVE picture
  (fix 2), with no GL program here. Its earlier figure stands: no
  timeouts, longest 2.4 ms.

### Seamless fixes: desktop mode, mouse grab, displays (branch seamless-fixes, 2026-12-10)

Four goals from the owner: the menu bar missing after desktop mode
(Ctrl-F2) and back; glitches and Finder window order in desktop mode;
the mouse grab for a full-screen game started from seamless mode; working
multi-display. Plus the anomaly below. Tested first in a background VM
(`open -g`), so not in the real full-screen Space (entering it needs the
emulator to be the active application). A foreground run with the Quake
III demo followed, further down. What needs a person is listed at the
end.

**The anomaly.** After a seamless session with the 0.1.0 build,
hostcheck counted 5 guest windows against 7 host windows. Two of the
extra ones were a 3440x1440 "SheepRazor" window at alpha 1 and a 3440x32
window at alpha 0 at y=-32. That is what macOS shows for a window in a
full-screen Space: the window at display size, and the title-bar window
above the screen. So the overlay was still full-screen. That matches the
missing menu bar: the guest's menu bar is drawn by the overlay. Two
causes, neither confirmed:
- The way out of the Space asked to leave once only. If the request was
  lost (the Space still animating in, the application inactive), the
  overlay stayed in the Space.
- hostcheck counted the host windows of every SheepRazor process, and
  several VMs were running.

Changes:
- hostcheck now counts only the windows of the process listening on the
  port (`lsof`), with `--pid` and `--label` to choose by hand, and
  reports desktop mode.
- The way out of the Space asks again every 3 seconds until the overlay
  is out. It also leaves from any state when desktop mode was switched
  off. On the way back the overlay's collection behaviour is put back as
  it was before the Space, and its size, position and contents are set
  again. The log says what the overlay is a second later
  (`seamless_overlay_describe`).

**Window order in desktop mode.** A window shown while the Space is
active lands on that Space, over the guest screen, and its host order no
longer matches the guest's. Now host windows made during desktop mode
are made but not shown (`HostWin::held`). When desktop mode ends they are
shown, all windows are placed again, and for 90 ticks host order changes
are not taken for user raises (`space_quiet`), so restacking sets the
order. testctl `debug space on|off` makes the host code act as if in
desktop mode without the Space, for tests. Checked that way: a Finder
window opened during "desktop mode" was held back (hostcheck 5 guest, 4
host), shown afterwards (5/5, order right); a back window raised during
it ended in the right order (6/6); the same with two guest displays.

**Mouse grab.** Seamless mode never grabbed the mouse (`want = false` in
`auto_mouse_grab`), so a game reading the mouse through its own ADB
handler (InputSprocket) got no movement. Now the automatic grab works as
in window mode:
- "the window has the focus" means any of our windows (the game's host
  window holds it, seldom the overlay);
- SDL keeps relative mode per window, in force while that window has the
  focus, so a grab is set on all our windows, and the VBL tick keeps new
  ones in step;
- while grabbed the overlay takes every press over the main display: the
  hidden host pointer stands still, and a press let through would land in
  another application;
- presses skip the seamless filtering and the right-button-as-Control
  conversion while grabbed.

The host cursor is hidden while grabbed. Seamless mode has no guest
cursor of its own to draw, so a game that shows the system's arrow
while it holds the mouse shows none. Grabs and releases go to
SEAMLESS_LOG with the focus window. Checked only that nothing grabs
without such a handler: the Finder and Kid Pix Studio Deluxe (full
screen) keep the system's handler (testctl `adb`). That test disk has no
InputSprocket game. The Quake III demo was tried later, in the foreground
run below.

**Displays.** Without `displays N`, seamless mode on macOS now gives the
guest one display per host display at startup, up to four. The count is
taken in VideoInit, before the guest builds the name registry.
`displays 1` keeps one (checked: `xd list` gives `ok 0`). With the
development Mac's two displays the guest got a second display. It took
the built-in display's size less its menu bar, 1512x949, and sat at
3440,491 on the host. That is all that was checked for this goal: the
default count, one log line, `xd list`, and one hold-back test with two
displays. The other gaps of model C stand: desktop mode shows the main
display only; the main display is always the host's primary; 3 and 4
displays and mixed scales are untested; nobody has looked at it. The new
default puts a guest display on the built-in screen of a two-display
Mac, at about 9% of a core idle (measured above).

Decided by the owner (2026-12-10): the guest's displays mirror the
host's, in number and in size, and this stays the default. For now the
following are acceptable:
- needing `displays N` where mirroring cannot be automatic;
- the idle cost of each extra display.

Both are interim. The goal is to mirror the host's displays
automatically, at no idle cost when nothing changes on an extra
display.

**Seen, not resolved** (three of these were dealt with later that day;
see "Follow-up in a background VM" below):
- hostcheck fails on a full-screen guest window. With Kid Pix up, the
  guest window was (-6, 8, 3453, 1439), the host window (0, 10, 3440,
  1430): the host window is clipped to the display. hostcheck should
  clip as well. *Fixed later the same day.*
- Once, on the first boot of the grab build, "Sorry, a system error
  occurred. unimplemented trap" came up after Disk First Aid. The disk
  had been left unclean by stopping the emulator. Fresh copies of the
  disk booted cleanly with the same build and the next one. Cause not
  established.
- A background VM's overlay takes the mouse when the user's pointer is
  in its menu bar strip (SEAMLESS_LOG: "app inactive, overlay visible
  TAKING-MOUSE" at pointer 3085,35). Known from earlier work on
  pass-through; it matters when tests run beside the user. *A misreading:
  that overlay is not on screen in a background VM. The window that took
  the mouse was the second display's overlay; fixed later the same day.*
- The grab changes are not limited to macOS, and were built only there.
  The Windows build gets them untested.

**Checked in the foreground, with the Quake III demo (2026-12-10, later
the same day).** The owner allowed a foreground run. Setup:
- a `cp -c` copy of the Quake VM's disk, with RAVE and OpenGL on and no
  `displays` line;
- two host displays: a 3440x1440 primary and the built-in 1512x982;
- testctl on port 5941, and no host input events of any kind;
- the application activated with `open -a` on the build's own path,
  since entering desktop mode needs it active.

Evidence came from SEAMLESS_LOG, hostcheck, a list of our host windows
(CGWindowList) and `screencapture -l` of our windows only. There were
three boots:
- one before the display fix below;
- two after it. On the last of these, the cycles began only once the
  guest had placed display 2 ("display call 1 on driver -52 (3440,481)").

1. *Menu bar after desktop mode.* Three round trips with testctl
   `desktop on|off` (the flag Ctrl-F2 toggles), on each boot. Every
   time:
   - "in the Space after 1 ticks";
   - "back after 46 ticks";
   - the overlay a second later at level 25, on the active Space, not
     full-screen, alpha 1, 3440x1440, application active;
   - hostcheck passing for every guest window (5/5 to 7/7, depending on
     the windows open);
   - our windows the overlay plus one per guest window, with no 3440x32
     title-bar window;
   - "asking again" never needed.

   A capture of the overlay alone on the fixed build, after the third
   round trip, shows the guest menu bar (Apple menu, File, Edit, View,
   Special, Help). It is opaque in rows 10–29, with rows 0–9 black and
   the rest transparent.
2. *Window order.* During desktop mode a Finder folder was opened by
   double-click, then an older window was clicked to the front. The new
   window was held back ("host window 'Extras' held back"). On return:
   - "desktop mode over: 7 host windows, 1 of them held back";
   - hostcheck exit 0, which includes the front-to-back order, at 7/7.
3. *Mouse grab.* MacQuake3 was started from the Finder, three times.
   - The grab came 1.0–1.1 s after the double-click. The game's
     InputSprocket handler goes in at launch, before any game window
     (`adb` "replaced"). The focus window at that moment was one of ours
     (a Finder window's, or the overlay).
   - Relative mode went on for all 8 of our windows, and for Quake's new
     ones as they came.
   - Quake drew its 1024x768 picture in a host window of its own
     (1026x770, in front of black backdrops over both displays). A
     capture of that window shows the game's id intro.
   - Typing `quit` in its console: "let go (the program is gone)",
     relative mode off, the system's handler back, the Finder's windows
     6/6.
   - testctl `grab letgo` (new) sets the flag Ctrl-F5 sets; it does not
     go through the hotkey itself. Result: "let go (by hand)"; still let
     go 3 s later with the game's handler in; the flag cleared when the
     game quit.
   - Focus moved away with `open -a Terminal` (the application in front
     before ours), then back with `open -a` on our build:
     - "let go (the window lost the focus)" and relative mode off for all
       10 windows;
     - 80 ms after coming back, "grabbed for the program" and relative
       mode on again.

   The user's pointer was held for at most 10 s each time.
4. *Second display.* testctl `drag` took 'Quake 3 Demo' by its title bar
   from the main display onto the second (guest 3440,481, host
   3440,491).
   - Its host window came up at 3542,593 on the built-in display.
   - A capture of that window shows it drawn whole, at 2x.
   - hostcheck 6/6.
   - Dragged back, likewise.
   - Each move to another display makes a new host window.

Afterwards the guest was shut down with the power key (`key 127`) and
Return. Each time the emulator quit within 3 s, leaving no dialog and no
Space.

**Found and fixed in that run:** each Ctrl-F2 resized and moved the
guest's second display twice. The application reads the built-in
display's menu bar as 33 rows outside desktop mode and 32 inside it
(`seamless_host_menubar_height_at`). An outside process read 32 both
outside desktop mode and inside it. So display 2 went 1512x949 →
1512x950 at 3440,480 and back. On each change the guest remade windows:
the Control Strip every time, and once the Finder's 'Quake 3 Demo'
window. Desktop mode then held those back as new windows.

Now each extra display keeps, for the length of desktop mode, the menu
bar height it had before.

On the first boot after the fix, display 2's one-time placement after
boot fell inside the first round trip, so that round trip shows an
"asked to move" line. The later round trips, and all three on the last
boot, gave:
- no "rows of menu bar", "asked to move" or "display call" lines;
- the same host window numbers throughout;
- "0 of them held back" (in check 2, only the new window).

**Seen in that run, not resolved:**
- Launched without `-g`, the application was active for 1.5 s, then the
  Terminal came back in front.
- After boot, the guest has display 2 at 3440,0 for 20–40 s, until its
  hooks are alive and it is moved to 3440,481 ("the guest has it at
  3440,0; asked to move it"). Until then the guest's idea of where
  display 2 lies differs from the host's.
- testctl: a menu held open with `down` closes again within about a
  second, so Special > Shut Down could not be chosen that way.
- In the Mac OS 9 Finder Cmd-N is New Folder, not a new window. Two empty
  folders were left in Quake 3 Demo on the test copy.
- The grab begins while Quake is still loading, before its window shows.
- testctl calls into `video_sdl3.cpp` (`SeamlessFakeLayout`,
  `seamless_set_fake_extra`, and now the grab calls) with no stub
  elsewhere. A Unix build without `--with-sdl3` would miss these symbols
  at link time. Not tried. *Stand-ins added later the same day.*

**Needs the owner's hands (not checked):**
- Pressing the real Ctrl-F2 key. testctl set the same flag; what the key
  adds is the hotkey path and the key's own release.
- In the game:
  - the view should follow the mouse (no host input was sent, so no
    movement reached it);
  - the real Ctrl-F5 should let go and hold;
  - Cmd-Tab away and back. The same focus change by `open -a` let go and
    grabbed again, but the key itself was not pressed.
- The pointer crossing onto the second display by hand, and a window
  dragged there with the mouse.

**Follow-up in a background VM (2026-12-10, evening).** The owner was
away. Every run was `open -g`, with testctl on port 5941, the same two
host displays, and no host input events.

- *Link failure without SDL3* (`b69cf437`). Stand-ins for the six
  functions a build without SDL3 video or seamless mode lacks:
  `VideoMouseGrabState`, `VideoMouseLetGo`, `SeamlessFakeLayout`,
  `seamless_set_fake_extra` and `seamless::HostOverlayShot` in
  testctl.cpp, and `video_new_display_size` in video.cpp. Each is
  defined under the opposite of the condition round the real one.
  - Checked by compiling the files that use them with `-UUSE_SDL3
    -UENABLE_SEAMLESS` and reading the symbols with `nm`: all six now
    resolve.
  - No Linux configure or link was run.
- *hostcheck and windows cut by a display* (`b3dd672e`). Each guest
  window is now cut to each display, as `HostFrame` does, and the pieces
  are compared display by display. Host windows are assigned to the
  display whose host rectangle holds them. The displays come from a new
  testctl command, `seamless displays`. An emulator without that command
  gets the old check. Checked with 'Quake 3 Demo' dragged by testctl:
  - plain layout: 7/7;
  - across the two displays (guest 3300–3717, 592–839): 8 pieces, 8 host
    windows;
  - partly off display 2's right and bottom edges: 7/7. The old
    hostcheck failed on that layout (host window 352x138 against the
    guest's 417x247);
  - partly off the main display's left edge ('Applications' at x = -90):
    7/7, where the old hostcheck failed.
- *A background VM taking the mouse* (`6cd887cf`). The earlier entry
  misread the log. In a VM that never came forward the main overlay is
  not on screen: the host hides it (`hidesOnDeactivate`), even though
  `isVisible` stays true and the log says "visible". The culprit was
  the second display's overlay. While a testctl press was held it came
  up solid over the whole built-in display (1512x949 at 3440,491,
  layer 0), and clicks there went to the emulator. It is now shown only
  while the emulator is the active application.
  - Before the fix it was on screen 0.4 s into the press. After it, no
    such window in 1.2 s.
  - Not checked since the change: that it still comes up during a press
    when the emulator *is* active. That needs the application
    activated.
- *Crash once at boot.* On one boot in about nine on this branch
  (JIT on, before the guest hooks went in), the Finder ran 68k code as
  PowerPC at 5003187c ("Illegal instruction" lines, then "guest bad
  access skipped: pc 50031890", Ticks 1040). It jumped to 4e058048. The
  emulator then died in its own fault report: `dump_disassembly`, called
  from `sigsegv_handler`, read the unmapped guest address
  (SheepRazor-2026-12-10-162609.ips). The next boot of the same disk was
  clean. Not investigated.
- *Display 2 at 3440,0 after boot.* The cause, from the guest's
  `Display Preferences` file: its 'scrn' resource, written at install
  (2026-12-07), holds one display. A display with no saved place starts
  to the right of the main one, top edges level. `DMMoveDisplay` called
  with no display state moves it but does not save the arrangement: the
  file was still dated 2026-12-07 after many moves. The move itself waits
  for the guest hooks, which go in once windows have been up 600 ticks
  (installing sooner crashed the guest). That gives about 18 s after
  display 2 appears, 31 s after launch. Mac OS 9.0.4 exports
  `DMSaveScreenPrefs` (`reserved1, saveFlags, reserved2`; selector
  $0632 in Universal Interfaces' Displays.h).

  Fix (`c9d0a6c6`): after a successful move, the guest call also makes
  `DMSaveScreenPrefs(0, 0, 0)`. Tried on a fresh copy of the test disk:
  1. First boot: "display arrangement saved: result 0". After shutdown
     the file is dated that day and holds a second 'scrn' resource (ID
     2558) with two entries: the main display at 0,0–3440,1430 and
     display 2 at 3440,481–4952,1430. The old 'scrn' (ID 3114, one
     entry) stays.
  2. Second boot: the first "display 2" line reads 3440,481 on the
     canvas, 13 s after launch. There was no move request, no display
     call and no second save.
  3. Window mode (`screen win/1024/768`) on the same disk: 1024x768, the
     usual desktop, no dialog.
  4. Seamless with `displays 1` on the same disk: one display,
     3440x1430, hostcheck 7/7, no dialog. The desktop showed a plain
     colour without its pattern. A control boot of an unsaved copy with
     `displays 1` showed the same, so the save did not cause it. Not
     investigated.

  The new 'scrn' also records the depth mode as $85 (32-bit), where the
  old one has $83 (8-bit). What that does to a later boot at another
  depth was not tried. The guest's Display Preferences file is now
  written whenever the host moves a display, `dm move` included.
- *hostcheck saw no host windows, twice.* Right after the left-edge
  drag, hostcheck twice found 0 host windows for the VM over about 15 s.
  The log had just placed 7, and a third run passed 7/7. Cause unknown.

**The owner's hands-on test of PR #3, and three fixes (2026-12-11).**
Passed by hand: Ctrl-F2 round trips (the menu bar stays on return), and
the Quake III demo (it runs; mouse input is good). Not tried, by the
owner's choice: more than two displays, other hosts. Three faults:

1. *The cursor vanished over guest windows on the second display.* It
   still worked, unseen. Cause: `video_set_cursor` showed or hid the host
   cursor by the first display's `cursorVisible` alone. Each display's
   driver gets its own `cscDrawHardwareCursor`: as the pointer crosses,
   the display it leaves hides the cursor and the one it reaches shows
   it. On display 2, display 1's says hidden, and SDL hid the cursor,
   which on macOS means inside our windows only (cursor rects). Fix: shown
   while any display shows it (`VideoCursorShown`).

   Checked in a background VM with VIDEO_LOG and the new testctl
   `cursor` (guest, SDL, each display, hotspot): with the guest pointer
   moved to display 2, "cursor shown on display 2 at 559,399", display 1
   hidden, and `ok guest 1 host 1 displays 0 1`. Back on display 1,
   `displays 1 0`, host still 1. Before the fix SDL's state would have
   been hidden on display 2. That the cursor is seen there is for the
   owner to check by hand: a background VM shows no cursor.

   The same crossing broke the hotspot guess. The driver infers a new
   cursor's hotspot from the move between its hidden and shown draws
   (`cscDrawHardwareCursor`), per display. On a display the pointer has
   just reached, the "old" position and hotspot are from its last visit,
   so a guess could compare positions on two displays. Now, when the
   pointer comes from another display, the hotspot it had there is kept
   ("cursor came to display N ... hotspot kept" in VIDEO_LOG). The
   `cursor` readback gives the hotspot (8,8 for the watch during boot,
   1,1 for the arrow), but no cursor other than the arrow was moved
   across displays: that is on the owner's list. In the Quake III demo
   `cursor` read `guest 0 host 0 displays 0 0` from the game's start to
   its quit: the game stays cursor-free.
2. *The empty menu bar stayed on over the full-screen game.* Our
   placeholder came back whenever the guest's menu-bar rows turned black
   ("guest screen black" at 07:07:30 in the owner's log, 2 s after the
   grab), which also happens when a game blanks the screen.

   A first fix kept it off while MBarHeight (0x0BAA) read 0, counting the
   height only once the guest's menu bar had been seen with a height since
   the guest last started (`seamless::ResetCount()`): during start-up it
   reads 0xFFFF, then 0 (07:29:33 to 07:29:42 on the test boot) with no
   menu bar hidden. In the Quake III demo, in a background VM from
   07:55:24 to 07:56:30, the height was 0 from the game's start, "guest
   screen black where its menu bar goes" was logged, and no placeholder
   was drawn. On quitting, the height went back to 20 at 07:56:29.672
   with the screen still black, to 0 at 29.718, and to 20 for good when
   the guest drew its menu bar at 30.755: the placeholder flashed for
   46 ms.

   So the height is not the test of a hidden menu bar. Kept (8187db13):
   the placeholder shows only until the guest's own menu bar is first
   seen, with a height, after each start. Black rows after that are a
   program's, and when the program is done the guest draws its menu bar
   again itself, which is what brings one back. The height only guards
   the start: through a restart the old menu bar stays on the screen (the
   rows did not turn black in two restarts, so no placeholder shows there,
   as before), and the height reads -1, then 0, until the guest's own is
   up. Checked on a boot and a restart with the new log line "the guest's
   menu bar is up since it started (height 20)": at 08:04:18.974, 10.7 s
   after the reset, and after the restart at 08:04:42.863, 10.6 s after
   its reset, not earlier. The Quake run had no reset between the game's
   start and its quit, so the latch could not have dropped there. This
   final form was not run against Quake (see below); it is on the
   owner's list.
3. *Ctrl-F5 in the Finder left no cursor.* In seamless mode the host
   cursor is the guest's, and a grab (SDL relative mode) hides it and
   holds it still. The owner's press at 07:11:55 put relative mode on for
   all 7 windows. Two ways out were weighed: a cursor shown during the
   grab, or the hotkey only letting go. The first would mean a hidden but
   moving pointer drawn by us, against SDL's own warping in relative mode,
   and risk to Quake's input, which works; and it cannot be checked in a
   background VM. Chosen: in seamless mode Ctrl-F5 grabs only while a
   program has replaced the ADB mouse handler (`ADBMouseHandlerReplaced`),
   as InputSprocket games do; otherwise it only lets go. Window mode
   grabs as before, since the guest draws its own cursor there.

   Checked with testctl `grab hotkey` (new; it presses the hotkey on the
   redraw thread) in the Finder: "mouse: hotkey: not grabbed, as no
   program has replaced the mouse handler", `grabbed 0`, cursor state
   unchanged. Letting go and grabbing again in a game with the hotkey is
   left to the owner: a background VM gets no grab.

The test VM ran at 26–33% CPU idle in the Finder (seamless, two
displays, JIT on), over the 20% asked of a second emulator during another
branch's timing slot.

*A background VM's full-screen game comes to the front.* The Quake run
was in a VM opened with `open -g`, reniced, while the owner was at the
Mac. When the game went full-screen (07:55:28) its black 3440x1430
window covered the main display, in front of the other apps. Our app was
then activated, probably by a click on that window, and grabbed the mouse
twice: 07:55:32.043 to 33.250, and 07:55:36.241 to 42.292, relative mode
on for all 10 windows; a click at 07:55:34.201 went to the guest. So no
full-screen game is to be run in a background VM while someone is at the
host. Whether a game's full-screen window should come in front while the
emulator is not the active app is a product question, not changed here.

**Windows redrawn slowly on the second display (2026-12-11).** The owner,
on 9b46ffed: a Finder window dragged on the main display moves with no
visible redraw; on display 2 it redraws line by line, top to bottom, after
every move, and once more when it goes back to the main display.

Cause: the JIT's guest loads and stores. Frame-buffer accesses are never
inlined (ppc-jit.cpp); they call `sheepshaver_jit_safe_load`/`safe_store`
and the like, which check the address with
`sheepshaver_jit_access_valid`. That knew RAM, ROM, SheepMem, the kernel
data and the first display's frame buffer; anything else went to
`sheepshaver_jit_page_mapped`, a `mincore()` call, at each access. The
other displays' frame buffers (in the reserved area, mapped read/write
from the start, `vm_init_reserved`) were not listed, so the guest drew
there at a system call per load or store. The move back to the main
display redraws the desktop the window uncovers on display 2, hence the
once more. Fix: `video.cpp` records where the extras' buffers lie
(`video_extra_start`/`_end`, from the first extra's initialisation, all
`VIDEO_EXTRA_MAX` of them) and the check accepts that range. Not the
interpreter's path, and not frame-present's code.

Measured in background VMs (seamless, two displays, JIT on, both displays
at Millions: display 1 3440x1430, display 2 1512x949, depth mode 0x85),
the Finder's Applications window (list view) dragged by testctl 600 pixels
across, four times on each display, and the time from the release to the
last frame in which that display changed (a temporary per-display count of
changed frames in `seamless_host_frame`, since removed):

| | display 1 | display 2 |
|---|---|---|
| before, per drag | 33, 43, 82, 94 ms | 229, 235, 240, 243 ms |
| after | 57, 63, 76, 81 ms | 11, 13, 34, 39 ms |
| frames changed per drag, before | 23–29 | 33–36 |
| after | 22–29 | 19–22 |

Before the fix, `sample` during display-2 drags found `mincore` in 2092
samples under the safe-store and safe-load calls, and none during
display-1 drags; after it, none. Host instructions per drag (one boot
each): display 1 3215 M, display 2 5467 M before; display 2 3189 M after.
That the line-by-line redraw is gone is for the owner to see: a background
VM's windows are not on screen.

The range accepted is the extras' three fixed slots in the reserved area,
in use or not. That area is mapped read/write when the emulator starts
(`vm_init_reserved`, or with the RAM in `vm_acquire_internal`) and never
released or remapped: on these hosts `vm_release_framebuffer` does
nothing, and a change of mode, depth or size only rewrites a display's
mode table, not where its buffer is. So the range cannot go stale while
the emulator runs. *For the merge:* jit-perf (#4) changes the JIT heavily.
If it moves or renames `sheepshaver_jit_access_valid` or the safe
load/store helpers, the merge must keep this check of
`video_extra_start`/`video_extra_end`; without it display 2's drawing
falls back to a system call per access.

**Display 2 offered only Millions of Colors (2026-12-11).** The owner, on
PR #3: Monitors offers display 2 Millions of Colors and nothing else. A
program that needs 256 colours or thousands must be able to run on either
display. (Different depths on the two displays already worked.)

Cause: the extras' mode tables (`extra_set_size` in `video.cpp`) listed
`APPLE_32_BIT` only, and the host copied their frame buffers as 32-bit
pixels. There was no colour table for them.

Change:

- `extra_set_size` lists the six depths, 1 bit to millions, as the first
  display does. Row bytes are `TrivialBytesPerRow` rounded up to a
  multiple of 4: QuickDraw wants an even number, and 1512 pixels at 1 bit
  would give 189.
- Each extra keeps its own colour table (`ExtraDisplay::pal`, with
  `pal_gen` counting changes). SetEntries and GetEntries use the
  display's own table: `mac_pal` for the first, the extra's for the
  others. SetEntries on an extra counts a change instead of calling
  `video_set_palette()`, so the first display's colours are not touched.
  On every display, SetEntries' sequential form now refuses a start and
  count past entry 255 instead of writing past the table.
- cscSetMode on an extra changes the depth at the current resolution,
  through `extra_mode_change` as cscSwitchMode does.
- No gamma on the extras: cscSetGamma returns noErr, as before.
- Host side (`video_sdl3.cpp`): each extra's entry carries its depth mode
  and row bytes, so a change of either lays the canvas out again. At
  millions the copy is as before. Below it, `seamless_convert_extra`
  keeps a copy of the display's frame buffer, compares it row by row, and
  converts only the changed bytes of each row to 32-bit pixels:
  - thousands widened as `(v<<3)|(v>>2)`, as SDL's table does for the
    first display;
  - 1 to 8 bits through the display's colour table.

  The copy is dropped at every new layout and, at 8 bits or fewer, when
  the display's colour table changes.
- testctl:
  - `xd N shot` writes the extra's frame buffer at any depth, through its
    own colour table;
  - `xd N canvas FILE` writes what the host canvas holds for that display,
    taken on the emulation thread after a frame;
  - `xd list` gives the row bytes.

  `dm depth REFNUM MODE ID` sets a display's depth, MODE 128 to 133.

Tested in a background VM: seamless, `debug space on`, JIT on, two
displays (3440x1430 and 1512x949), the Finder's Applications window on
display 2. For each case, `xd 2 shot` (the guest's frame buffer through
the guest's colours) was compared with `xd 2 canvas` (what the host shows).
Every Display Manager call returned 0.

| display 2 | display 1 | frame buffer against canvas | display 2's colours |
|---|---|---|---|
| millions | millions | identical | 193; desktop 99,99,156 |
| 256 | millions | identical | 38; desktop 102,102,153, the 8-bit table's nearest |
| 256 | thousands | identical | as above; 119 pixels changed, the guest's own redraw of the window's title icon |
| thousands | 256 | identical | 52; the desktop pattern in 5-bit steps |
| 16, 4, 2 colours | 256 | identical | 12, 4 and 2 colours |
| millions | 256 | identical | as in the first row, but for the guest's redraw of the title icon and column header |
| 256, after a 600-pixel window drag on display 2 | millions | identical | as in the second row |

Display 1 at 256 colours kept its own colours (desktop 135,135,179) while
display 2 kept its own (102,102,153). Every depth the Display Manager set
was then listed by `xd list` with the expected row bytes (192, 380, 756,
1512, 3024, 6048).

**A guest restart with display 2 at 256 colours (2026-12-11).** The guest
keeps a display's depth in PRAM only when the Display Manager saves the
screen preferences, as Monitors does on a change. Background VM, testctl:

- `dm depth` alone (no save), then Special > Restart: display 2 came back
  at millions. That is the guest's own behaviour.
- `dm depth` to 256 colours, then `dm move` (which saves the screen
  preferences), then Special > Restart: display 2 came back at 256 colours
  (mode 0x83, 1512 bytes a row) at the same place, 3440,481. Frame buffer
  and canvas were identical: 40 colours, desktop 102,102,153. The boot
  reached the menu bar latch 11 s after the reset, with no stall, and kept
  display 2.
- A cold start of the emulator afterwards also brought display 2 back at
  256 colours.

**After the merge of main (2026-12-11).** Main brought the frame
presentation work: among other things, the other displays are compared 15
times a second once nothing has changed for 10 seconds. Commit 4f673ba7
compares a display at 1 to 8 bits as soon as the guest sets its colours, so
a fade there starts at once. Checked again on the merged head, in a
background VM:

- a window dragged across display 2 at 256 colours: frame buffer and
  canvas identical 2 s later (151,537 pixels changed);
- display 2 switched to thousands: identical, 101 colours.

Not tested, for the owner:

- Monitors itself, offering the six depths for display 2, and its save
  over a restart;
- a game at 256 colours or thousands on display 2;
- a gamma fade on display 2.

The pictures on screen are not tested either: a background VM's windows
are not on screen.

**Desktop mode for full-screen games (2026-12-11).** The coordinator, after
the owner's test of PR #3: when a full-screen game starts, switch to desktop
mode (Ctrl-F2's full-screen Space) on our own, and back when it ends. The
Space brings the whole screen, and the host's menu bar and Dock out of the
way.

Choices:

- **Trigger: the guest's menu bar hidden.** That is MBarHeight (0x0BAA) at
  0 once the guest's own menu bar has been up since it last started (the
  latch of 8187db13, now kept in an atomic the tick reads), with no menu
  open. The guest sets the height to 0 while a contextual menu is open, so
  an open menu does not count.
  - DrawSprocket games hide the menu bar: the Quake III demo had 0 from
    its start to its quit.
  - A game drawing straight to the screen with no window would be missed
    by a test of windows covering the screen, and in seamless mode such a
    game shows nothing on the host at all. The menu bar covers it.
  - DrawSprocket's context going active would be more direct, but it
    would mean patching DrawSprocket's calls, and it misses games without
    it. A program hiding the menu bar wants the whole screen in any case.
- **Debounce both ways** (`seamless::AutoDesktop`, pure and unit tested):
  - on after 30 ticks (half a second) hidden, short runs of the other
    value left out (below);
  - off after 90 ticks (a second and a half) shown. Quake's 46 ms of
    height 20 at quit, with the screen still black, is 3 ticks;
  - after any switch, no other for 120 ticks counted while the Space is
    settled, so the animations in and out cannot churn;
  - counted only while it is settled: no switch while the Space is on its
    way in (state 1 before it is reached) or out (state 2), while the
    application is in the background, or while the guest's button is
    held. A game that ends while the emulator is in the background leaves
    the Space when the emulator is in front again.
- **Leaving only if it turned desktop mode on.** If desktop mode was on
  when the menu bar went (Ctrl-F2 before or during the half second), it is
  the user's and stays on. If it goes off while ours (Ctrl-F2, the user
  taking the window out of the Space, the Space never reached), it is not
  turned on again until the menu bar has been back for 1.5 s. Off and on
  again by hand makes it the user's.
- **A press during the way in** no longer ends desktop mode: the press
  handler that ends it for a press in a guest window on another Space now
  waits until the Space has been reached.
- **The strip above the guest screen.** In the Space the overlay is the
  display's size and the frame is letterboxed in it. The rows above the
  guest screen (`seamless_top`) are filled black in present, every frame,
  and the hint `SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY` is "0", as
  for Ctrl-F2. From the code: black, never the host's menu bar or desktop.
  Not seen on a screen.
- **Display 2.** The Space takes the main display only, as Ctrl-F2 does.
  The other displays keep their host windows: in the Quake III demo,
  DrawSprocket's black backdrop window there. Windows the guest opens on
  them during desktop mode are held back until it ends, as for Ctrl-F2:
  a known gap.
- **The pref `autodesktop`**, default true. False keeps a full-screen
  program among the host's windows, as before; for a test VM on a shared
  Mac, so that a game cannot move the user's screen into a Space.
- **testctl:** `poke ADDR HEX` writes guest low memory or RAM (16 bytes at
  most); `autodesktop on|off` sets the switch; `seamless` adds `auto N` (1
  desktop mode is ours, +2 the switch is on). With `debug space on`,
  desktop mode no longer goes into a real Space, and the switch takes the
  application as active.

**MBarHeight is kept per process.** The Process Manager swaps low-memory
globals such as MBarHeight at each context switch, and the VBL tick reads
whichever process is current. Measured in a background VM (process name and
height sampled through testctl):

- on a fresh boot the Finder and the Control Strip Extension both have 20;
- background processes get turns of 1 to 3 ticks about every half second;
- so while a game has 0, the tick reads 20 for a tick or two now and then,
  and a test's write to 0x0BAA lands in whichever process is current.

Without a filter these turns broke the hidden run about every 30 ticks.
`AutoDesktop` now leaves out a run of the other value up to 6 ticks long
(`GLITCH_TICKS`). On the 7th tick the filtered value flips, and its run is
counted from the start of the contrary run. Three unit tests cover it: a game
that yields 2 ticks in 30, a background process at 0 behind the Finder, and
a short run inside a long one.

Tested in a background VM (`debug space on`, so no real Space; testctl
writes MBarHeight only while the Finder is current, and reads it back),
before the merge of main:

- on after 0.52, 0.51 and 0.57 s with the menu bar hidden;
- off after 1.51 and 1.54 s with it back;
- a 46 ms blip of the menu bar (Quake III's quit) changed nothing;
- desktop mode set on by hand before the program was left on, not owned;
- turned off by hand during the program, it stayed off, and came on again
  for the next program;
- the pref off (`autodesktop off`) kept it off;
- a contextual menu (the guest sets MBarHeight 0 itself) opened with no
  desktop mode;
- the displays and `xd list` unchanged afterwards; 3 "on" and 2 "off"
  lines in the log; no Space entered; no host input;
- during the hidden cases the Control Strip Extension took its turns at
  20, and the filter left them out.

The same test on the merged head passed but for one wall-clock bound: off
after 1.82 s against "about 1.5". On after 0.67 s. The switches count guest
ticks, and the guest's Ticks ran at 45 to 47 a second in this background
VM at every depth of display 2: 90 ticks at that rate is 1.9 s. Frame
presentation's notes give VideoVBL 48 to 55 a second in background runs,
in main as well. The run before the merge implied about 60 a second. Not
settled: whether the merge or the host's load (load average 5.5 to 7.4)
lowered it. This belongs with the lost ticks under investigation on the
`present-rate` branch. It does not hold up desktop mode, whose timings are
in ticks.

Not tested, for the owner (the switch moves the screen into a Space, so it
cannot be run in the background while the owner is at the Mac):

- the Space switch itself with the Quake III demo: in at the game's start,
  out after quitting, once each way;
- the strip above the guest screen: black, with no host menu bar, also
  with the pointer at the top edge;
- the mouse grab in the Space, and Ctrl-F5;
- Cmd-Tab away and back during the game: which Space comes back, and that
  the grab comes back;
- windows held back during desktop mode appearing afterwards (the same
  path as Ctrl-F2's, not run here: `debug space` keeps the Space away);
- Ctrl-F2 during the game: out, and not back in until the game ends;
- display 2 during the game.

**Background test VMs on the owner's screen (2026-12-11).** Two background
runs showed the guest's Finder windows as host windows on the owner's
screen, six windows each time, until each VM shut down: 09:54:35 to
09:59:03, and 10:02:33 to 10:03:05. At 09:55:26 a click of the owner's landed on one: the
emulator became the active application, and the guest got a 1 s drag. No
mouse grab and no Space.

- **Cause:** the scripts sent testctl's `debug space on` and `debug
  nooverlay on` once the guest hooks were in. The Finder opens its windows
  about 10 s before that, and `debug space` only holds back windows made
  after it.
- **Fix:** `SEAMLESS_DEBUG=space,nooverlay` in the environment sets the
  switches before the overlay window is made. The overlay is then made
  hidden, and every host window is held back from the first one. The
  switch is documented in AGENTS.md.
- **An outside check:** a separate process polls the host's on-screen
  window list (`CGWindowListCopyWindowInfo` with on-screen-only) every 80
  ms. It kills the test VM's process at once if that process has any
  window on screen.
  - Tested on a throwaway copy of the VM, with a build without the switch
    and sound off: the overlay was caught and the process killed 15 ms
    after the guest reset, before any boot screen was drawn. The process
    was gone 11 ms after the kill, and the slowest poll took 44 ms.
  - With the switch, from launch to shut-down: 2,808 polls, no window of
    the VM on screen.
- From the code, not seen: the overlay's resign-key observer (from the
  transparent window code) hides and shows the window again. An overlay
  hidden by testctl while it was the key window could come back. Made
  hidden from the start, it never becomes key.

### JIT performance, against SheepStation PR #40 (branch jit-perf, 2026-12-10)

SheepStation's PR #40 (merged 2026-12-10) is a 17-item performance campaign
on their PowerPC-to-AArch64 JIT, measured on 9.2.2 with MacBench,
Speedometer, CINEBENCH 2003, Fractal Carbon, Photoshop and iTunes. Their JIT
has grown apart from ours: it has a soft TLB (XLATE), a 68k DR arena and an
FP/vector register allocator. Ours has none of these. Read only: no
comments or reactions there.

How each item maps here:

| PR item | What | Here |
|---|---|---|
| #2 | one 128-bit probe for lvx/stvx under XLATE | Not reachable: no soft TLB, and 9.0.4 work hardly uses AltiVec (opcode 4 ends 8 blocks of 2.8 million in the Quake run). |
| #3, #9 | FP/vector register allocator (V8–V31), NEON lowerings | Later. Our allocator holds GPRs only (x21–x28). First, FP has to be compiled at all (below). |
| 10.8, 10.9 | SDL3 scanout dirty regions, idle wake-ups | Not the JIT. Our video path is different. |
| #4 | native scalar FP, dead-FPRF elision, out-of-line special cases, lfd/stfd pairs | Applies, and is the largest gap in code generation: no FP arithmetic is compiled here (below). |
| 10.5 | XER[CA] kept in the host carry flag within a block | Applies; we store CA to memory after each carrying op. Not measured yet. |
| 10.6 | integer ALU micro-bloat (divw, sraw, CR logic, rlwinm as UBFX) | Applies in part. Not measured yet. |
| #1, #7 | AltiVec FP and saturation | Not reachable for 9.0.4 work. |
| 10.1 | flat jump-cache table for indirect branches | Applies: blr, bctr and bcctr always return to the C dispatcher here. |
| #5 | cold XLATE flush moved out of line | No XLATE here. |
| #6 | self-loops keep registers across the backward branch | Applies: backward branches never chain here, so every loop iteration goes through the dispatcher. |
| #8 | bigger block and site pools, no mid-workload flushes | Applies in spirit. Our pools do not fill (0 sites lost), but the whole code cache is thrown away for another reason (below). |
| 10.3 | 68k DR arena register, mtlr/blr forwarding | Arena: not here. mtlr-to-blr forwarding: minor. |
| 10.4, 10.7 | spcflags poll and bail-outs out of line | Only needed once backward branches chain. |
| 10.2 (dropped) | bigger JIT TLB | No TLB here. |

Baseline (main 7c5d0b18, Quake III demo `timedemo 1; demo demo001` in a
background VM, 9.0.4, jit on): 47.9 f/s, 1,346 frames in 28.1 s; the
whole run (boot, demo, shut-down) 110 s, 1.39 × 10^12 host instructions
retired. Host load 16 on 10 cores and `sample` attached for 10 s of the
demo, so this is not comparable with the 54–55 f/s measured earlier.
Instructions retired cover the whole 110 s run, of which the demo is 28 s.

`SS_JIT_STATS` over that run: 2.80 million compiles for at most 58,000
live blocks; 524 full flushes not caused by a full cache; 567,000 blocks
ended at an FP arithmetic instruction (opcode 59: 351,000; 63: 216,000),
other causes 2,300. In 3,772 samples of the CPU thread during the demo:

- 466 (12%) in `ppc_jit_aarch64_flush`, nearly all in
  `sys_icache_invalidate`, called from `ppc-cpu.cpp:870`;
- 636 (17%) compiling, most of it compiling again what the flushes threw
  away;
- 164 in `sheepshaver_jit_fp_load` and `sheepshaver_jit_fp_store` (every
  lfs, lfd, stfs and stfd is a C call);
- the FP arithmetic itself in the interpreter, with the rest of each
  interpreter block after it.

Line 870 is the interpreter's decode cache (32,768 entries) filling up.
It resets the interpreter's block cache, which is right, and through
`invalidate_cache()` also the JIT's whole code cache, which is not
needed: no guest code changed. The decode cache fills quickly here
because the JIT hands every FP instruction to the interpreter, which
decodes a block from there, and because each icbi (473,000 in the run,
32 bytes each) drops interpreter blocks that are then decoded again.

The plan, one commit each, measured against main:

1. The decode cache resets only the interpreter's caches.
2. FP arithmetic compiled: opcodes 59 and 63 without Rc (fadd, fsub,
   fmul, fdiv, fmadd, fmsub, fnmadd, fnmsub, in both precisions), frsp,
   fctiwz and fcmpu, with FPSCR[FPRF] set exactly as the interpreter sets
   it. The interpreter runs with `PPC_ENABLE_FPU_EXCEPTIONS` 0, so FPRF
   is its only FPSCR change, and only when VE is clear. Host FPCR already
   follows the guest's RN (set at mtfsf, mtfsfi, mtfsb0 and mtfsb1), so
   no rounding sync per instruction. fsqrt, frsqrte, fres, fctiw and
   fcmpo stay with the interpreter.
3. Then, by a new profile: lfs, lfd, stfs and stfd inline instead of C
   calls, or FPRF computed only when a later instruction can read it.
4. Later candidates: backward branches that chain (with a spcflags poll),
   a jump cache for blr and bctr.

Step 1 (27e2bcc5), measured 2026-12-10 on the Quake III demo as above
(no `sample` attached), main 08b54e38 and step 1 run alternately in the
order main, step 1, step 1, main:

| Run | Demo | f/s | Whole run | Instructions retired | Compiles (failed) | Other full flushes |
|---|---|---|---|---|---|---|
| main | 25.2 s | 53.4 | 106.5 s | 1.334 × 10^12 | 2,813,870 (320,410) | 525 |
| step 1 | 22.4 s | 60.2 | 101.0 s | 1.323 × 10^12 | 319,039 (91,199) | 0 |
| step 1 | 19.7 s | 68.3 | 98.2 s | 1.376 × 10^12 | 305,657 (87,927) | 0 |
| main | 25.3 s | 53.2 | 108.1 s | 1.378 × 10^12 | 2,817,768 (320,246) | 525 |

- Means: 53.3 f/s on main and 64.3 f/s with step 1, a gain of 21%. Demo
  time falls from 25.3 s to 21.1 s. Compiles fall by 89%, and the 525
  flushes are gone.
- Instructions retired cover the whole run. That includes the boot and the
  idle time waiting for the Finder, which grows with the host's load, so it
  does not separate the builds. The demo time does.
- Host load averaged 30 to 59 on 10 cores during these runs. Three other
  agents' emulators were running throughout (seamless, NewWorld and
  Mac OS 8.6 work), plus one user process and Spotlight indexing.
- The spread between the two step 1 runs (60 and 68 f/s) is that load.
  Every step 1 run beat every main run.

Step 2, FP arithmetic compiled (2026-12-10):

- **What is compiled.** fadd, fsub, fmul, fdiv, fmadd, fmsub, fnmadd and
  fnmsub in both precisions, plus frsp, fctiwz, fsel, fcmpu and fcmpo,
  all without Rc. Each is done the way the interpreter's own code does
  it:
  - the same host operation in the same operand order, so NaN payloads
    and signed zeros match;
  - single precision rounds the double result to a float;
  - FPRF is set from the result unless VE is set, as `fp_classify` does.
    fnmadds and fnmsubs negate after rounding and classify as a double,
    as the interpreter does.
- **fcmpo** is compiled as fcmpu, unlike the plan above: with
  `PPC_ENABLE_FPU_EXCEPTIONS` 0 the interpreter treats them the same.
- **Left to the interpreter:** fsqrt, fsqrts, frsqrte, fres, fctiw,
  mtfsfi, mtfsb0, mtfsb1 and mcrfs.
- **The old native code was replaced.** Most of it sat behind guards
  that sent the instruction to the interpreter, and it was wrong in four
  places:
  - fsel was compiled when frC was f0, the one case that slipped past
    the guards. It compared frA with itself (FCMPE D0,D0), not with zero,
    so it chose frC whatever frA's sign, unless frA was a NaN. That was
    a live miscompilation in main.
  - fmsub and fnmsub were swapped: AArch64's FMSUB computes B−A·C.
  - fnmadds and fnmsubs negated before rounding.
  - fctiwz converted to 64 bits, so it gave the wrong word out of range
    and for NaN.
- **The removed helper.** `sheepshaver_jit_fp_op`, the C helper for
  fadd, fsub, fdiv and fcmpu, is gone.
- **Self-test.** `SS_JIT_SELFTEST` gains an FP routine of 63 operations on
  awkward operands (±0, ±inf, quiet and signalling NaNs, double and float
  denormals, out-of-range integers). Each operation stores its result and
  FPSCR (CR for the compares). The routine runs interpreted and then
  compiled, under four FPSCR settings: nearest, VE set, toward zero and
  downward. The two runs must store the same bits.
  - It compiles as one native block.
  - A planted fault (fadd emitted as fsub) fails all four settings.
  - The old JIT also passes it, because it handed these operations to
    the interpreter.
- **A checker fix.** The checker (`PPC_A64_JIT_VERIFY`) restored the
  guest registers between its interpreted and compiled runs, but not the
  host rounding mode.
  - A block that ends with mtfsf then ran its compiled half under the
    mode the interpreted half had left. Graphing Calculator's
    round-to-integer idiom hits this: mtfsfi to round toward zero, then
    fadd with 2^52, stfd, two lwz, then mtfsf to put the mode back.
  - The result was 88 false differences, each in the last bit, at three
    blocks.
  - The checker now saves the host mode with the registers and restores
    it.
- **Checker runs.** In the GC run, Demo > Full Demo ran for 180 s
  (curves, then the 3D surfaces) with `rave false`, so that Graphing
  Calculator draws in its own code. The GC run checked 1.35 × 10^9
  blocks with none different, then shut down cleanly. The Quake III demo
  ran to the end under the checker (9.8 f/s), and checked 2.70 × 10^9
  blocks with none different. Its `SS_JIT_STATS` counted 475 failed
  compiles, against about 90,000 with step 1, now that FP arithmetic no
  longer ends blocks.
- **The boot crash** seen by the seamless work (`dump_disassembly` from
  `sigsegv_handler`, after the Finder ran 68k code as PowerPC) has not
  appeared in any run here: the main and step 1 Quake runs, both checker
  runs, and the self-tests.

Step 2 (a9511847), measured 2026-12-10 on the Quake III demo as for step
1, against step 1 in the order step 1, step 2, step 2, step 1:

| Run | Demo | f/s | Whole run | Instructions retired | Compiles (failed) | Other full flushes |
|---|---|---|---|---|---|---|
| step 1 | 20.3 s | 66.2 | 105.6 s | 1.388 × 10^12 | 335,285 (88,060) | 0 |
| step 2 | 17.7 s | 76.0 | 93.9 s | 1.358 × 10^12 | 223,685 (474) | 0 |
| step 2 | 17.6 s | 76.7 | 94.0 s | 1.330 × 10^12 | 227,160 (474) | 0 |
| step 1 | 19.1 s | 70.5 | 99.0 s | 1.373 × 10^12 | 355,150 (110,235) | 0 |

- Means: 68.4 f/s with step 1 and 76.4 f/s with step 2, a gain of 12%;
  demo time falls from 19.7 s to 17.7 s. Steps 1 and 2 together give
  about 35% over main, chaining each step's gain in its own session
  (1.21 × 1.12). Main's 53.3 f/s was measured in another session under
  another load, so 76.4 against it (43%) is not a fair comparison.
- Failed compiles fall from about 100,000 to 474 and compiles by a third:
  blocks no longer end at FP arithmetic, so there are fewer, longer ones.
- The host was quieter than for step 1: load averages 9 to 11 on 10
  cores. One or two other agents' emulators ran throughout (Mac OS 8.6,
  then NewWorld 9.1 and 9.2.1 work). Every step 2 run beat every step 1
  run.

Step 3, FP loads and stores inline (2026-12-10):

- **What changed.** lfs, lfd, stfs and stfd, in all their forms
  (indexed, update, unaligned), used to call a C helper every time. Now
  they load and store inline wherever lwz and stw do: the regions mapped
  one to one, checked the same way. Elsewhere they still call the
  helper.
  - lfs widens with FCVT, as the interpreter's C does.
  - stfs follows `fp_store_single_convert`: it copies the double's bits,
    except when the exponent is 874 to 896 (the single denormals), where
    FCVT rounds.
- **Stores over compiled code.** An inline store into a line that holds
  compiled code takes the helper, as for stw. An 8-byte stfd can also
  start in a line without code and run into the next one, which has
  code. So FP stores that run into the next line take the helper too.
  - Integer stores look only at their first line, as before.
  - The interpreter notes stores that run across a line: the new
    "stfd cross" case passes interpreted.
- **Self-test.**
  - Two new self-modifying-code cases: "stfs", and "stfd cross" (a stfd
    whose last 4 bytes rewrite the first instruction of a compiled
    block).
  - The FP routine gains a load and store section:
    - each input through stfs and lfs;
    - float words through lfs, stfd and stfs: a signalling NaN,
      denormals, -inf;
    - four inputs at the edges of the stfs exponent window (873, 874,
      896 and 897);
    - the indexed, update and unaligned forms.

    Its results are compared under the four FPSCR settings, as before.
  - The FP routine moved above the cases' pages, which now reach
    area + 0x3C000.
  - 0 of 33 failed.
- **Planted faults.** Two were planted to show the self-test catches
  them:
  - With the crossing check left out, "stfd cross compiled" failed: the
    old code still ran.
  - With the window's B.LS changed to B.LO, stfs of the exponent-896
    input failed under all four settings.
- **Checker runs.** The checker compares registers, and memory at each
  address the interpreted run wrote. So a wrong stored value would show,
  but not a stray store elsewhere.
  - Graphing Calculator, 180 s of Full Demo: 1.33 × 10^9 blocks
    checked, none different.
  - Quake III demo, run to the end at 9.6 f/s: 2.46 × 10^9 blocks
    checked, none different.
  - Both shut down cleanly, with no "Illegal instruction" or bad-access
    lines.
- TaskMaker and Kid Pix, on the step 3 release build with `jit true`, in
  window mode, on a copy of the trimmed 9.0.4 apps disk (TaskMaker added
  from the share's copy). Each was opened from the Finder by keyboard
  and quit, and the guest shut down cleanly.
  - TaskMaker 2.2.4: a new player and the game's first screen. It ran in
    black and white, because the fresh copy has too small a memory
    partition for colour.
  - Kid Pix Studio Deluxe: switched the guest to 256 colours, as it asks,
    and showed its main menu.
  - No "Illegal instruction" or bad-access lines in either log.

Step 3 (c5777a48), measured 2026-12-10 on the Quake III demo, against
step 2, in the order step 2, step 3, step 3, step 2:

| Run | Demo | f/s | Whole run | Instructions retired | Compiles (failed) | Other full flushes |
|---|---|---|---|---|---|---|
| step 2 | 18.4 s | 73.3 | 96.0 s | 1.292 × 10^12 | 230,911 (474) | 0 |
| step 3 | 18.1 s | 74.4 | 96.2 s | 1.264 × 10^12 | 250,113 (475) | 0 |
| step 3 | 18.1 s | 74.4 | 97.4 s | 1.266 × 10^12 | 238,509 (474) | 0 |
| step 2 | 18.1 s | 74.2 | 96.3 s | 1.328 × 10^12 | 247,863 (475) | 0 |

- Means: 73.8 f/s with step 2 and 74.4 f/s with step 3, a gain of 1%.
  That is within the spread of the step 2 runs (73.3 to 74.2), so it is
  no measurable gain on this demo. The demo's FP loads and stores were
  not a large cost.
- Step 3 stays in: it is checked, and was never slower. Its runs retired
  2 to 5% fewer instructions, though that count includes the idle time
  (see step 1).
- Three other agents' emulators ran throughout (frame timing, Mac OS
  8.6, NewWorld 9.1), with load averages of 10 to 15. Step 2's own speed
  fell from 76.4 to 73.8 f/s against the earlier table: that is the
  load.

Profile after step 3 (2026-12-10): `sample` over the whole Quake III
demo run, 62.7 f/s under sampling. The guest CPU thread had 3,789
samples:

| Where | Samples | Share |
|---|---|---|
| Compiled code, own time (989 of them unwound no further) | about 2,040 | 54% |
| Host OpenGL, entered from guest native ops (`GLDispatch`, `present`) | 1,027 | 27% |
| The dispatch loop: finding the next block (`ppc-cpu.cpp:911–912`) | 416 | 11% |
| Special flags: interrupts, the 60 Hz VBL, the video present | 248 | 7% |
| The interpreter's own loop | under 10 | 0% |

- Of the dispatch loop's 416, 183 are the stack probe
  (`___chkstk_darwin`) and prologue of `jit_compile_block`.
  `ppc_jit_aarch64_compile` calls it on every cache hit, and its frame
  is large. Another 130 are the first block-cache lookup, in
  `ppc_jit_aarch64_compile` (lines 4765–4766); the second, in
  `jit_compile_block`, has 27 (lines 4434, 4442, 4452). Another 32 are
  real compiles, which the table leaves out.
- The Mac OS 8.6 agent, profiling main's JIT on the same demo, found the
  same two lookups and the stack probe at about 37% of the samples while
  the demo waits for DHCP.
- `present` (`aglSwapBuffers`) has 731 samples, 19% of the thread. 297
  of them wait for the GPU (`waitUntilCompleted` under
  `rave_gpu::flush`, from `gl::ContextRead`). The readback is
  synchronous every frame. About 290 more are the per-pixel copy into
  the guest's pixel map, with the mask and gamma tested at each pixel,
  and 48 are `and_region`. These are OpenGL work, not JIT work. About a
  third of the thread is host OpenGL and the VBL, so this demo caps what
  any further JIT step can show; a benchmark bound by the processor is
  needed to see those steps.
- Next steps, from this:
  1. On a cache hit, fill in the block in `ppc_jit_aarch64_compile` and
     return, without calling `jit_compile_block`. Small, and worth up to
     5% of the CPU thread.
  2. A jump cache for `blr` and `bctr` inside compiled code, so that
     indirect branches stop returning to the dispatch loop.
  3. Set FPRF only where a later instruction can read it.

SRBench (3cfc3e85, 2026-12-10): a guest program bound by the processor,
to time the JIT where the Quake demo cannot. `tools/jitbench/mkbench.py`
writes it as a MacBinary application. It runs four kernels and times each
with the time base:

| Kernel | What it exercises |
|---|---|
| fib | recursive Fibonacci: `bl`, `blr`, stack frames |
| dispatch | a byte-code loop calling eight handlers through a table (`mtctr`, `bctrl`) |
| mandel | a Mandelbrot set in double precision |
| crc | a table-driven CRC-32 over 64 KB |

- It makes no Toolbox calls until it is done. Each kernel's checksum is
  computed in Python too, so a miscompiled run shows.
- `tools/jitbench/benchread.py` reads the results over testctl.
- It runs from the Startup Items of a copy of the 9.0.4 test disk, which
  then shuts down.

Step 4, one lookup on a cache hit (f7d08c9f, 2026-12-10).
`ppc_jit_aarch64_compile` now answers a hit itself, and calls
`jit_compile_block` (now never inlined) only to compile. A hit no longer
pays for the second lookup, nor for the stack probe and prologue of
`jit_compile_block`'s large frame.

- `SS_JIT_STATS` counts hits with the compiles, as before; the hit path
  had first skipped the count and the 5-second report.
- Gates, all passed:
  - `SS_JIT_SELFTEST=1`: 0 of 33 failed.
  - The checker build:
    - Graphing Calculator: 0 blocks differed;
    - Quake III demo: 0 differed;
    - SRBench: 1.90 × 10^9 blocks checked, 0 differed, checksums right.
  - Each run shut down cleanly.

Step 5, a jump cache for `blr` and `bctr` (7e7dbbe0, 2026-12-10). Every
`blr` and `bctr` returned to the dispatcher. Now the exit looks the
target up in a direct-mapped table of 4096 entries. If a block is there
and no special flag is up, it branches to that block's chain entry, as a
chained exit does.

- The flags are tested as the dispatcher tests them, so a loop through
  indirect branches still takes interrupts.
- An entry is set when a block is inserted or found by the dispatcher. It
  is cleared when the block is dropped, and on every flush.
- `SS_JIT_CHECK=1` checks that each entry names a live block.
- `SS_JIT_JUMP_CACHE=0` turns it off. `SS_DISABLE_JIT_CHAIN` and the
  checker build turn it off too.
- Gates:
  - `SS_JIT_SELFTEST=1`: 0 of 33 failed.
  - SRBench with `SS_JIT_CHECK=1`: checksums right, no check failures.
  - The checker build: Graphing Calculator, 1.25 × 10^9 blocks checked,
    and the Quake III demo, 2.44 × 10^9; 0 differed in each.
  - `SS_JIT_CHECK=1` on the release build: Graphing Calculator and the
    Quake demo, no check failures.
  - The checker gate proves little here. The checker turns chaining off,
    and with it the jump cache, so it checks the blocks but never the new
    exit. The table checks and the checksums are what cover it.
- The cache is used. SRBench on the same build, two runs each way,
  alternating, without `SS_JIT_STATS`; means of the two:

  | Run | fib | dispatch | mandel | crc | Total |
  |---|---|---|---|---|---|
  | jump cache on | 1.66 s | 1.24 s | 2.62 s | 2.75 s | 8.27 s |
  | `SS_JIT_JUMP_CACHE=0` | 2.39 s | 2.84 s | 2.61 s | 2.76 s | 10.59 s |

  fib and dispatch, the two kernels built on `blr` and `bctr`, are 30%
  and 56% faster. mandel and crc do not change. Load was 6 to 8, with one
  other agent's emulator running.

  A first table here, of one run each way, was measured with
  `SS_JIT_STATS=1`, and is withdrawn: see "`SS_JIT_STATS` skews timings"
  below.
- mandel and crc still return to the dispatcher on every iteration of
  their loops, because backward branches are never chained, so that
  loops reach the dispatcher's flag test. A backward chain that tests the
  flags inline, as the jump cache does, would let loops stay in compiled
  code. That is a candidate for a later step.

Step 6, FPRF only where it is read (2869f364, 2026-12-10). Every compiled
FP arithmetic instruction worked FPSCR[FPRF] out from its result. Now the
compiler remembers the last such update it emitted in the block. When the
next one comes, and nothing in between read FPSCR or changed VE, it
patches the first word of the earlier one into a branch over it.

- This is safe because a block is straight-line code that leaves only at
  its end, and each update writes all five FPRF bits under the same VE
  test. The last update before a reader, or before the block's end, stays.
- `jit_fprf_keeps_pending()` lists what may come in between:
  - non-FP instructions;
  - FP arithmetic and `fsel`;
  - `fcmpu` and `fcmpo`, which rewrite only FPCC;
  - `frsp`, `fctiwz` and the moves.

  Every other form of opcodes 59 and 63, and every record form, ends the
  run. An FP instruction compiled later is therefore safe until someone
  adds it to the list.
- `SS_JIT_STATS` counts the updates compiled and those jumped over:

  | Workload | Compiled | Jumped over |
  |---|---|---|
  | Graphing Calculator | 1,842 | 1,362 |
  | Quake III demo | 4,792 | 3,708 |
  | SRBench | 366 | 260 |
- Gates:
  - `SS_JIT_SELFTEST=1`: 0 of 33 failed. The FP self-test now also runs
    its operations back to back with a single `mffs` at the end, so an
    update dropped before a reader shows. With the barrier before `mffs`
    removed, 3 of the 33 fail.
  - The checker build, 0 differed in each:

    | Workload | Blocks checked | Also |
    |---|---|---|
    | Graphing Calculator | 1.26 × 10^9 | |
    | Quake III demo | 2.45 × 10^9 | |
    | SRBench | 1.94 × 10^9 | checksums right |
  - Each run shut down cleanly. In the SRBench run, the first power key
    was lost under the checker's slowness, and a second one shut the
    guest down.

`SS_JIT_STATS` skews timings (2026-12-10). From step 4, a cache hit with
`SS_JIT_STATS` set called the 5-second report, which reads the clock. A
hit comes on every return to the dispatcher, and the clock read doubled
the cost of one. With it, SRBench's crc took 6.7 s on steps 4 to 6,
against 3.2 s on step 3, which never reports on a hit. Without it, crc
takes 2.8 s. The run scripts had set it on every run.

- The timings below are without it.
- 8c812895 has the hit path try the report once in 1,024 hits.
- Time with `SS_JIT_STATS` off.

Steps 1 to 6 timed (2026-12-10). The release builds of main and of each
step from 3 on ran side by side. There were two rounds, the second in
reverse order, each running SRBench on every build and then the Quake III
timedemo on every build. `SS_JIT_STATS` was off. Load on the 10-core
host was 11 to 40 in the first round, with two or three other agents'
emulators running, and 5 to 11 in the second, with at most one.

These runs were taken under load and do not meet the timing rules
adopted the same evening: the 1-minute load average under 4 at the
start and end of each run, and no other emulator timing. The
conclusions below are to be checked by a rerun under those rules.

SRBench, seconds, means of the two rounds (checksums right in all ten
runs):

| Build | fib | dispatch | mandel | crc | Total |
|---|---|---|---|---|---|
| main | 3.27 | 3.25 | 10.00 | 3.20 | 19.72 |
| step 3 (c5777a48) | 3.38 | 3.27 | 3.42 | 3.21 | 13.28 |
| step 4 (f7d08c9f) | 2.33 | 3.49 | 2.57 | 2.76 | 11.15 |
| step 5 (7e7dbbe0) | 1.62 | 1.24 | 2.60 | 2.76 | 8.21 |
| step 6 (2869f364) | 1.59 | 1.23 | 2.29 | 2.76 | 7.87 |

- Each kernel's two runs agree within 0.32 s, and most within 0.1 s,
  despite the change in load between the rounds.
- Steps 1 to 3 cut mandel from 10.0 s to 3.4 s, with FP arithmetic and
  FP loads and stores compiled.
- Step 4 takes 16% off the total. fib, mandel and crc, which return to
  the dispatcher on every call or iteration, are 14% to 31% faster.
  dispatch is 7% slower in both rounds, which is unexplained.
- Step 5 takes 26% off the total: fib and dispatch.
- Step 6 takes 4% off the total, 12% off mandel.
- Main to step 6: 19.72 s to 7.87 s, 2.5 times as fast.

Quake III timedemo, frames a second (1,346 frames):

| Build | Round 1 | Round 2 | Mean |
|---|---|---|---|
| main | 55.3 | 55.3 | 55.3 |
| step 3 | 80.2 | 82.5 | 81.4 |
| step 4 | 83.7 | 86.5 | 85.1 |
| step 5 | 85.1 | 89.3 | 87.2 |
| step 6 | 87.2 | 89.5 | 88.4 |

- Main to step 6: 55.3 to 88.4 frames a second, 60% more.
- Steps 4 to 6 each add 1 to 4 frames a second. The builds come in the
  same order in both rounds, but each step's gain is within the
  difference between a build's two rounds, of up to 4.2 frames a
  second.
- The demo's frame rate is bounded by the host OpenGL path as well,
  which is why SRBench is the measure for these steps.

Lookups with no block (2026-12-10). The Linux arm64 work found main's
dispatcher, on the Mac, finding no block about 4.5 million times a second,
against 2,300 compiles a second. To see where, `SS_JIT_STATS` now also counts these lookups (8c812895). A
miss is a PC whose first instruction the JIT does not compile. The
no-code cache answers it, and the interpreter runs from there to the
next branch.

- None of the misses are blr or bctr targets. A target the JIT compiles
  is found by the lookup. The jump cache saves the trip to the dispatcher
  for those, which is a different cost.
- Main and step 6 were measured, with the counter built into each.

Misses a second while each program works:

| Run | main | step 6 |
|---|---|---|
| SRBench, mandel | 34 to 38 million | at most 8,700, all the run |
| Quake III timedemo | 1.1 to 3.4 million | 0.52 to 0.58 million |
| Graphing Calculator, graphing | 0.3 to 3.4 million | 0.18 to 0.60 million |

Main's misses were FP instructions, which main does not compile:

- In mandel, two PCs in the loop: fmul and fmadd, half each, each the
  start of five interpreted instructions. That is mandel's 10 s.
- In Quake: fsubs 33%, fcmpo 24%, fmuls 15%, isync 11%, fadds 5%,
  fmadds 4%.
- In Graphing Calculator: fcmpo 42%, isync 15%, fmul 14%, fmadd 10%,
  fsubs 9%, fctiwz 7%.

Steps 2 and 3 compile all of these. Only main and step 6 were measured;
the drop is put down to steps 2 and 3 by what they compile. At step 6,
what is left is isync, which the JIT leaves to the interpreter
(`compile_one`, case 19.150): 96% of Quake's misses and 99% of Graphing
Calculator's. Two PCs carry nearly all of them.

- A routine in the ROM image, 0x312f54 past `ROM_BASE`, that saves the
  FP registers. The isync comes just before the stores, so the
  interpreter runs the isync and the 36 instructions after it, nearly
  all of them FP stores, to the routine's return. It is 98% of Graphing
  Calculator's misses and 16% of Quake's. No ROM patch in
  `rom_patches.cpp` touches it.
- In Quake, a routine in the application's memory that is an isync and
  a return and nothing else, called 410,000 to 470,000 times a second
  during the demo. Each call costs two trips to the dispatcher, and the return
  runs in the interpreter.
- The rest are small: lswx and stswx in the 68k emulator's move code,
  about 17,000 a second during the demo; and stfiwx in Quake, about 0.1%.

These lengths come from a report printed during the demo, by the
corrected counter (below). The report at exit reads guest memory the
program has freed by then, and its lengths are wrong for programs' PCs.

A profile (`sample`, 10 s) of the emulation thread while Graphing
Calculator graphs, on step 6 with the counter: 6,385 samples, none idle.
In 1,556 of them, the stack does not unwind past compiled code to
`main`.

| Where | Share |
|---|---|
| `ppc_jit_aarch64_compile`, the lookup itself | 11.8% |
| `sheepshaver_jit_safe_store`, stores outside the inline range | 5.4% |
| `powerpc_cpu::execute`, the dispatcher and interpreter loops | 4.5% |
| Interpreted FP loads and stores (the FP save above) | 3.7% |
| `sheepshaver_jit_safe_stw` and `safe_lwz` | 2.2% |

- Nearly all the rest, about 70%, is compiled code.
- The dispatcher took about 25 million lookups a second; 1.3% of them
  missed.
- Stores into lines with code were about 15,800 in all, so the
  safe-store share is not the store check. It is stores to addresses
  outside the inline range, perhaps the frame buffer; not yet checked.

What these point to, by their share in that profile:

1. The returns to the dispatcher: the lookup and the loops, about 16%.
   Count them by cause first. Backward branches that return on every
   iteration for the flag test are one cause, to be chained with an
   inline test.
2. Stores and loads through the safe helpers, about 8%. Find which
   addresses they are, and give the inline check their range if it is
   the frame buffer.
3. isync, about 4% plus its share of the lookups and the loops. This is
   the cheapest of the three. Pending icbi lines exist only when the
   interpreter ran an icbi; the compiled icbi invalidates at once. So a
   compiled isync can test the interpreter's pending range inline and
   fall through when it is empty. When it is not, it calls a helper and
   returns to the dispatcher. That removes nearly all the remaining
   misses, and it compiles the FP save and Quake's isync routine.

The miss counter's count of interpreted instructions first stopped at
isync and sc. The interpreter goes on past them, ending its blocks only at
branches and emulator ops. The counter now follows the interpreter.

The head, with the corrected counter, ran the Quake demo once more with
`SS_JIT_STATS` on: 80.2 frames a second, and a clean shut-down.

Steps 7 to 10 and the block-cache faults (2026-12-10). Each step was
checked with the self-test (0 of 33 failed) and, where the checker can
see it, on the checker build. Not yet timed: the timing batch below
comes after them.

- isync compiled (bbf3ca58). The compiled icbi invalidates its line at
  once, so icbi lines are pending only when the interpreter ran an icbi.
  The compiled isync reads the interpreter's pending range and goes on
  when it is empty. This compiles the FP save routine in the ROM and
  Quake's isync routine above.
- Returns to the dispatcher counted by cause (badeae23), with
  `SS_JIT_STATS`. Branches back were 97% of the returns over SRBench and
  89% over the Graphing Calculator demo.
- Branches back chain (665b6b58), after testing the flags as the
  dispatcher would. Returns to the dispatcher, counted: SRBench 1,038
  million to 27 million; the Graphing Calculator demo (193 s) 1,985
  million to 307 million. Of those 307 million, 99.4% are blr or bctr
  whose target is compiled; why the jump cache did not send them there
  is being counted (below).
- lwzx and stwx inline (f747a0da), as lwz and stw. They had called a
  helper for every access.
- The frame buffer inline (e7a9757c). Every frame buffer lies in the
  reserved area that `vm_init_reserved()` maps read and write once for
  the emulator's life, so the area is one more inline range, although
  `screen_base` moves. A probe build counted the helper calls over the
  Graphing Calculator demo: stores to the frame buffer through the
  helper fell from 163 million to none.
- What is left in the helpers after that: about 1.2 billion calls over
  the same demo, nearly all `safe_lwz` and `safe_stw` from lmw and stmw,
  which move their words one by one through the helper (599 million
  loads and 593 to 599 million stores, all to RAM). Next: a RAM fast
  path in the lmw and stmw helpers (done: "lmw and stmw in RAM", below).

The checker build (`-DPPC_A64_JIT_VERIFY=1`), blocks checked, 0
differing in every run:

| Commit | Graphing Calculator | Quake III demo | SRBench |
|---|---|---|---|
| 9540f918 | 1.13 × 10^9 | 2.47 × 10^9 | |
| bbf3ca58 | 1.14 × 10^9 | 2.47 × 10^9 | 1.98 × 10^9 |
| f747a0da | | 2.46 × 10^9 | 1.89 × 10^9 |
| e7a9757c | 1.08 × 10^9 | 2.46 × 10^9 | 1.89 × 10^9 |

The checker runs without chaining, so 7e7dbbe0 and 665b6b58 are
checked only by the programs running right.

Two faults in the decoded-block cache, which the interpreter uses with
or without the JIT. Either could leave the interpreter running old code
after the guest changed it.

- 6ee99490: `clear_range` walked the hash lines from the range's start
  to its end. A range over 128 KB wraps round the 0x8000-line hash, and
  the walk missed blocks in the middle. Such ranges now scan the active
  list.
- 9540f918: a decoded block spanned its last instruction to its entry
  pc, and `intersect()` asked only whether either end lay in the range.
  One icbi line in the middle of a block missed it. And blocks are filed
  under their entry pc, so a block that began before the range and ran
  into it was not seen. Blocks now span first to last instruction, any
  overlap kills them, and the walk covers how far blocks reach on either
  side (kept in static members, so the cache keeps its size for the
  Windows dyngen templates).
- Both, with 46507c55 below, are on `newworld` too, as 23d58a13,
  f934d47c and 7ad6c0d7, with the same `git patch-id`.

The fault dump (46507c55). At the end of `sigsegv_handler`,
`dump_disassembly()` read the guest code round pc. When pc had no
memory behind it, that read faulted inside the handler, and the crash
report showed the second fault. Each word is now checked first
(`mach_vm_read_overwrite()` on macOS, `VirtualQuery()` on Windows,
`mincore()` elsewhere).

Boots (2026-12-10, 22:06 to 22:32). 20 pairs of seamless boots with
`jit true`, main and badeae23 started 5 s apart in each pair, the ports
swapped each round, to the Finder, 60 s there, and a clean shut-down
with the power key: 40 of 40 clean, no guest faults logged, no crash
reports. The Finder came after 11 to 15 s on main and 10 to 12 s on
badeae23. The host was heavily loaded: load average 43 to 63 round
22:30, with three checker-build emulators of this branch and other
agents timing Quake. Single boots of 665b6b58 and of e7a9757c were
clean too.

Main was clean in all 20 as well, so the pairs did not reproduce the
boot crash recorded under seamless-fixes ("Crash once at boot": one boot
in about nine, the crash at 16:26 on 2026-12-10). That crash came from a
build of `seamless-fixes` at b69cf437, whose CPU and JIT code is main's,
on a VM with `screen seamless`, `jit true`, `rave true`, `opengl true`,
`ether slirp`, `frameskip 1` and 256 MB, and a 9.0.4 disk with the RAVE
and OpenGL libraries installed. The pairs ran `rave false`,
`opengl false`, `nosound true`, no network, on another copy of the 9.0.4
disk. At one in nine, 20 clean boots in a row come about one time in ten
((8/9)^20 = 0.095). So this test neither confirms nor rules out that the
cache fixes cured that crash, and main's 20 do not show it gone from
main. A test of it needs the crash's own settings and more boots: about
26 of main to see it once with 95% odds, and on the order of 60 of each
build to tell the two apart.

The Finder at rest (2026-12-10). The frame-presentation work saw 15 to
36 compiles and 200 to 270 invalidations a second while the guest sat
idle at the Finder. Three idle boots of e7a9757c (`screen seamless`,
`jit true`, `rave false`, `opengl false`, no sound, no network, 256 MB)
with `SS_JIT_STATS` and `SS_JIT_DUMP`, counted from 20 s after the
Finder, found three things.

- Invalidations: 200 to 270 ranges a second, each a single 32-byte
  line. The compiled icbi invalidates each line at once. With icbi left
  to the interpreter (`SS_JIT_DENY=31.982`), which joins contiguous
  lines until an isync, the same idle made 1 to 3 ranges a second. So
  the guest flushes runs of contiguous lines.
- Recompiles: 15 to 36 blocks a second dropped and compiled again, the
  same either way, with about 31,000 to 33,000 blocks live. The dump
  shows about 25 pcs compiled again and again, each 1 to 1.5 times a
  second, in about 10 KB of RAM (the address differs from boot to
  boot). The guest words there, read 12 times 1 s apart while they were
  being recompiled, never changed. So the guest flushes code that it has
  not changed. Reads 1 s apart would miss a change made and undone in
  between.
- Lookups: 48,000 to 74,000 returns to the dispatcher a second, 94 to
  96% of them blr or bctr to a target that is compiled, which the jump
  cache should have taken. The hottest targets are the 68k emulator's
  opcode handlers, 8 bytes apart in the table at `ROM_BASE` + 0x480000,
  such as +0x10370, +0x14370 and +0x24370. Those three share one jump
  cache slot, which was the low 12 bits of the word address. So the
  idle Finder's 68k code went back to the dispatcher on nearly every 68k
  instruction, and any 68k code would.

What can be avoided:

1. Joining the compiled icbi's lines, as the interpreter does, would cut
   the ranges about a hundredfold but not the recompiles. It puts the
   flush off until the isync, as the interpreter always has. Done next
   (below).
2. The recompiles could be avoided only by keeping a dropped block and
   taking it back when its guest words are unchanged. At 15 to 36 a
   second, that is not worth its complexity.
3. Folding the bits above the table's size into the jump cache slot
   would part those handlers. To be done after 1, and measured.

icbi joins its lines (2026-12-11). The compiled icbi hands its line to
the CPU's `add_icbi_line()`, which the interpreter's icbi now calls too:
a line that follows on from the pending run joins it, any other line
invalidates the run first and starts a new one, and isync invalidates
what is left. icbi still ends its block and returns to the dispatcher.
Counted at the Finder at rest as above, from 22 s to 77 s after the
Finder came up. Before: build o (e7a9757c, plus the lmw/stmw path and
jump-cache counts of the next steps, which do not touch icbi). After:
two boots of the change alone.

| A second | Before | After, boot 1 | After, boot 2 |
|---|---|---|---|
| Ranges | 227 | 2.1 | 2.2 |
| Ranges over code | 12.5 | 2.1 | 2.1 |
| Blocks dropped | 17.9 | 17.4 | 17.9 |
| Dispatcher lookups | 49,500 | 46,400 | 47,800 |

No full flushes after the boot in any of them. The ranges fell a
hundredfold, as with icbi left to the interpreter. The recompiles did
not change: a run that now arrives as one range drops the same blocks
its lines dropped one by one. About every 1.6 s the guest flushes the
same 10 KB or so of code it has not changed.

Gates: the self-test, 0 of 33 failed; the checker over the Graphing
Calculator demo, 1.13 × 10^9 blocks, none differing; two seamless boots,
both clean. The checker over the Quake III demo was first stopped
partway, when another branch's timing took the machine, at 2.23 × 10^9
blocks with none differing; the full run, later, checked 2.57 × 10^9
blocks, none differing, and the demo ran to its end (1,346 frames).
What they do not cover: the checker skips blocks with an icbi, and
before an isync block's compiled run its interpreted run has
already flushed the pending lines. So the compiled isync's flush and
exit, now taken after every run of icbi lines (about twice a second at
the Finder), are not checked; the boots and the demo runs go through
them. The risk: code that runs what it has just flushed with icbi, with
no isync between, runs the old code until the next isync or the next
icbi elsewhere. The architecture asks for the isync there, and the
interpreter has always worked this way.

Failed compiles at boot rose from 29 to about 100 with this change. A
range of 16 KB or more empties the cache of failed compiles, and
coalesced runs reach that size. That is about 70 more one-instruction
attempts a boot, not worth changing.

A shut-down that did not finish (2026-12-11). During the Linux port
work, one power-key shut-down in three on the Mac stayed up over 4
minutes, with the JIT on and a build of main. The desktop and menus
were gone, Ticks kept running, and a whole core was busy. A sample of it
puts 45% in `ppc_jit_aarch64_compile` and `jit_compile_block`, but only
at the lines that find a compiled block and return it, with no code
generation. The rest is in three addresses of compiled code. So the
guest was going round a loop of a few blocks that came back to the
dispatcher every time; it was not recompiling. What it was waiting for
is not known. On main, that lookup goes through `jit_compile_block`,
whose large stack frame is probed on every call: 10% of the sample. On
this branch the lookup returns without that call.

Tried here with the same disk image, ROM and settings (window
1024×768, RAVE, sound, slirp, JIT on), SS_JIT_STATS on, each on a fresh
copy of the disk, with the key 30 s or 5 s after the Finder:

| Build | Shut-downs | Done within 6 s of the key |
|---|---|---|
| main | 5 | 5 |
| e7a9757c (icbi a line at a time) | 3 | 3 |
| icbi joined | 6 | 6 |

The load was 7 to 24. In two more runs, both on main's build, the key
came while Graphing Calculator, a startup item on that disk, was still
opening. No dialog was shown, the shut-down never began, and the guest
sat idle (93% of its sample in `idle_wait`). That is the script's
timing, not this fault. During a shut-down about 600 blocks are dropped
and 6,300 compiled, with or without the icbi change; the ranges are
2,100 a line at a time, 70 joined. At 1 in 3, 14 clean shut-downs in a
row would come about 0.3% of the time, so that run differed in some way.
A guess: its disk had been booted before, while each of these started
from a fresh copy, as did the repeat that shut down at once. Nothing
points at the invalidation work. For the next one: a sample with
`SS_JIT_DUMP` set would map the three addresses back to guest code, and
a run with `jit false` would show whether it needs the JIT.

The jump cache slot (2026-12-11). Build o counted, for each blr or bctr
that went back to the dispatcher although its target was compiled, what
the target's jump cache slot held. In one seamless boot left at the
Finder (93 s in all): the target itself, with a flag up, 6,520 times;
nothing, 818; another pc, 29,208,330. So nearly every such return was
two targets taking turns in one slot. The block dump of that boot has
114,679 compiled pcs; 7,609 of them lie in the 68k emulator's handler
table (`ROM_BASE` + 0x480000, 512 KB), and indexed by the low bits of
the word address they shared 1,721 of the 4,096 slots, up to 22 to a
slot. The slot is now the word address with the bits above the table's
size folded in (`jit_jc_index()`: pc XOR pc shifted down by the table's
bits, then the table's bits from bit 2), one more instruction in the
compiled exit. With 4,096 slots the same handlers then use 3,169 slots,
at most 10 to one. A table four times larger spreads them over 5,782
slots, at most 4 to one, so the table went from 4,096 to 16,384 slots
(256 KB; only a full flush clears it).

Counted at the Finder at rest as for icbi above (22 s to 77 s after the
Finder, one seamless boot each, `SS_JIT_STATS`): build q is fb651ab2,
r adds the folded slot, s also the larger table. Counts do not depend on
the load.

| A second | q (fb651ab2) | r: slot folded | s: and 16,384 slots |
|---|---|---|---|
| Dispatcher lookups | 46,400 / 47,800 (two boots) | 18,900 | 4,300 |
| blr/bctr whose slot named another pc | 48,500 (build o) | 17,900 | 3,200 |
| blr/bctr whose slot was right, a flag up | 44 (build o) | 94 | 103 |
| Ranges | 2.1 / 2.2 | 2.1 | 2.1 |
| Blocks dropped | 17.4 / 17.9 | 17.9 | 17.9 |

Build q has no slot counts; build o (e7a9757c plus the counts) stands in
for it there. So the Finder at rest goes back to the dispatcher about
eleven times less often. Over the Graphing Calculator demo, build s
looked up 20.8 million blocks in 171 s, 19.2 million of them blr or
bctr whose slot named another pc. 665b6b58 had 307 million returns over
a 193 s run of the same demo; the two runs differ in length and
settings, so that is only a rough comparison, to be redone side by side.
A table of 65,536 slots (1 MB) was not tried.

Gates for s: the self-test, 0 of 33 failed; `SS_JIT_CHECK=1`, which
checks that each jump cache entry sits in its own slot and names a live
block, over a seamless boot left at the Finder (199 checks) and the
Graphing Calculator demo (512 checks), none failing; seamless boots of r
and s, all clean. The checker build cannot test this change: it turns
chaining off, and the jump cache with it.

In the full Quake III checker run of fb651ab2, the power key sent 3 s
after the Finder came back brought no dialog; a second key 8 s later
shut the guest down in 9 s. The checker build is slow and the Finder
was still opening a window: the script's timing, not a fault.

lmw and stmw in RAM (2026-12-11). The compiled lmw and stmw call a
helper, which moved each word through `safe_lwz` or `safe_stw`: a range
check per word, and for stmw a store note per word. Over the Graphing
Calculator demo that was about 1.2 billion calls, all to RAM (above).
When every word lies in RAM, and for stmw none in the zero page, the
helpers now move the words directly, and stmw notes its store once (at
most 128 bytes, within the store check's two lines). Other addresses
take the old path. Gates: the self-test, 0 of 33 failed; the checker
build over the Quake III demo, 2.49 × 10^9 blocks checked, none
differing, the demo to its end (the power key sent 15 s after the
Finder came back shut it down at once); `SS_JIT_CHECK=1` over a seamless
boot left at the Finder, 199 checks, none failing; three seamless boots,
clean. All taken at a load of 5 to 13, none timed.

Timing batch, main (7c5d0b18) against the head (4329d56b), 2026-12-11
05:53 to 06:14, under the timing lock, one run at a time, alternating:
three rounds, the second in reverse order, of SRBench and the Quake III
timedemo, window 1024×768, `SS_JIT_STATS` off. **Under load,
provisional:** Spotlight's indexers held the 1-minute load at 3.3 to 11
(10 cores); no run started at 3 or less. A run with a load above 8 at
either end was repeated, at most twice; six were (all of main), and are
left out below. Their results were within the spread of the rest
(SRBench 19.48 and 19.64 s, Quake 57.0, 57.2, 56.9 and 57.0 fps). One
kept run started above 8: SRBench main in round 1, at 10.8 (third try).

| Run (round, order) | Loads, in run order | main | head | main / head |
|---|---|---|---|---|
| SRBench total, s, round 1 | 10.8–6.7, 6.7–5.3 | 19.61 | 5.02 | 3.91 |
| SRBench, round 2 (head first) | 5.1–4.1, 4.1–5.3 | 19.68 | 5.05 | 3.90 |
| SRBench, round 3 | 3.6–5.2, 5.2–4.2 | 19.60 | 5.11 | 3.84 |
| Quake III fps, round 1 | 4.8–3.3, 3.3–5.1 | 57.3 | 94.1 | 0.609 |
| Quake III, round 2 (head first) | 5.3–3.8, 3.8–3.6 | 57.3 | 94.6 | 0.606 |
| Quake III, round 3 | 4.4–5.2, 5.2–7.6 | 57.1 | 94.2 | 0.606 |

So SRBench runs 3.9 times as fast as on main (19.63 s to 5.06 s) and the
Quake III demo 65% faster (57.2 to 94.3 fps, 1,346 frames in 23.5 s to
14.3 s). Kernel means, main to head: fib 3.39 to 0.89 s, dispatch 3.22 to
0.40 s, mandel 9.86 to 2.17 s, crc 3.15 to 1.59 s; checksums right in all
18 runs. Against 2869f364's earlier figures (taken under heavier load,
7.87 s and 88.4 fps), the later steps took SRBench from 7.87 to 5.06 s,
most of it in dispatch (1.23 to 0.40 s) and crc (2.76 to 1.59 s), and
Quake from 88.4 to 94.3 fps; the steps after 2869f364 are not timed one
by one. No crashes and no guest faults logged in the batch.

Merge of main 6e54f812 (2026-12-11). faa60de5 brings frame-present,
arm64-spinlock and seamless-fixes into this branch; no file conflicted.
Main's `sheepshaver_jit_access_valid()` accepts the other displays'
frame buffer slots (`video_extra_start` to `video_extra_end`), and is
kept beside e7a9757c's reserved-area range. The slots lie inside the
reserved area, from `VIDEO_FIRST_BUFFER` (80 MB) for 3 × 48 MB, so
compiled loads and stores there were already inline on this branch;
main's range serves the helpers (`safe_lwz`, `safe_stw`, and lmw and
stmw away from RAM). With the spinlock, spcflags keeps its layout, and
the compiled code still only loads the flags word. Checks on the merged
head, 11:21 to 11:37, under the timing lock:

- `SS_JIT_SELFTEST=1`: 0 of 33 failed.
- The checker build, side by side, not timed. SRBench: 1,897,713,118
  blocks checked, 0 differed, checksums right. Graphing Calculator demo,
  150 s: 1,233,510,239 checked, 0 differed.
- Seamless, `displays 2` (guest displays 3440×1430 and 1512×949),
  `jit true`: the Applications window dragged four times on display 1,
  across, and four times on display 2. Display 2's frame buffer equalled
  its host canvas (0 of 1512×949 pixels differed), and an 8 s `sample`
  during the display 2 drags found no `mincore` and no
  `sheepshaver_jit_page_mapped`. Host instructions over each drag and
  the 1.5 s after it: 14.6 × 10^9 on display 1, 9.0 × 10^9 on display 2.
  So a drag on display 2 costs no more than one on display 1.
- SRBench, main 6e54f812 against the merged head, window 1024×768 made
  hidden (a scratch patch), one run at a time, two pairs, the second in
  reverse order:

| Pair | Loads, in run order | main | head | main / head |
|---|---|---|---|---|
| 1 | 2.81–3.68, 3.68–3.94 | 19.78 | 5.10 | 3.87 |
| 2 (head first) | 2.93–3.35, 2.95–3.49 | 19.70 | 5.08 | 3.88 |

All four runs ended under load 4. Pair 2 meets the start rule (load 3 or
less); pair 1's head run started at 3.68. Means 19.74 s and 5.09 s, 3.88
times as fast, as before the merge (19.63 and 5.06 s). Kernel means,
main to head: fib 3.52 to 0.85 s, dispatch 3.19 to 0.41 s, mandel 9.84 to
2.22 s, crc 3.19 to 1.62 s. Checksums right in all four; no faults, no
crashes. Not run on the merged head: the Quake III demo (no full-screen
game while the owner is at the Mac), and Windows and Linux builds.

### Linux arm64 (branch linux-arm64, 2026-12-10)

Goal: build and boot Mac OS 9.0.4 on Linux on AArch64, then run the
AArch64 JIT there. Test host: Raspberry Pi 5 (Cortex-A76, ARMv8.2, 4
cores, 8 GB), Debian 13 (trixie), Raspberry Pi kernel 6.18 (the 2712
build: 16 KB pages, 47-bit user addresses), gcc 14.2, SDL 3.2.10 from
Debian.

Build, natively on the Pi (the packages are those the Pi lacked; it
already had build-essential and pkg-config):

```
sudo apt-get install --no-install-recommends autoconf automake libtool \
    libsdl3-dev libgmp-dev libmpfr-dev
cd SheepRazor/src/Unix
./autogen.sh --with-sdl3 --with-gtk=no
make -j4
```

- Debian's SDL 3.2.10 is enough: the Linux build compiles and links
  against it with no 3.4 call (the Windows track uses 3.4.22).
- `--with-gtk=no` leaves out the prefs editor; the VMs use `nogui true`.
- hfsutils is not packaged in trixie. The test disks were prepared on the
  Mac and copied over sparsely.
- Changes needed (commit 119524c8):
  - configure.ac: Linux does not let a program map page 0
    (`vm.mmap_min_addr`), so real addressing fails. On aarch64 Linux,
    direct addressing is now the default, at 0x400000000000, the macOS
    AArch64 build's offset (since lowered to 0x4000000000: see "4 KB
    pages and the offset" below). The offset test acquired the guest ranges at
    their own sizes, some of which are not whole 16 KB pages, and failed;
    it now rounds each range out to host pages.
  - configure.ac: with the JIT on (the default) and direct addressing,
    a64-jit.cpp is built and `USE_AARCH64_JIT` defined. The `jit`
    preference still decides at run time; dyngen is not used.
  - sheepshaver_glue.cpp: Linux declares mincore's vector as unsigned
    char.
  - seamless.cpp: stdarg.h, time.h and sys/time.h, which macOS pulled in
    by other routes. (testctl and video stand-ins for builds without the
    SDL3 seamless calls came from main, fb59a25e.)

The build scripts here ran configure directly; `./autogen.sh` with the
options above was run afterwards and gives the same configuration.

Run: window mode, under SDL's offscreen video driver with dummy audio
(no display needed), testctl for clicks and screenshots. The offscreen
driver has a fixed 1024×768 display and ignores `screen win/W/H`. One
boot in each mode was also run on X11, under Xvfb (1280×1024×24,
`SDL_VIDEO_DRIVER=x11`): the 1024×768 window appeared, and `xwd -root`
showed the Finder in it. (Wayland and XWayland: see below. A physical
display is untried.)

Results:

- Interpreter (`jit false`): boots 9.0.4 to the Finder (13.9 s).
- JIT (`jit true`): `SS_JIT_SELFTEST=1` passes, 0 of 25 failed, exit
  0. Boots to the Finder (17.0 s) and runs the Graphing Calculator demo;
  its screenshots match the interpreter's.
- Checker build (configure with
  `CXXFLAGS="-g -O2 -DPPC_A64_JIT_VERIFY=1"`, in its own tree): boots to
  the Finder in 185 s; 383 million blocks checked, 0 differed, 258,000
  not checked. The shutdown was sent as soon as the Finder came up and
  missed the menu (next point), so this run was stopped by signal.
- Boot to the Finder on 119524c8, on one copy of the clean disk shared
  by both VMs, each boot after a clean shutdown, none beside the stray
  emulator below: interpreter 13.3–14.5 s (n=3, one on X11), JIT
  17.2–18.4 s (n=4, one on X11).
- Mac check of 119524c8 (Release build in its own derived-data folder):
  `SS_JIT_SELFTEST=1` 0 of 25 failed, exit 0; boots 9.0.4 and runs the
  Graphing Calculator bench below with and without the JIT.
- Under testctl, CurApName reads "Finder" some seconds before the
  Finder's menu bar is drawn; a script that shuts down at once misses
  the menu. Wait about 20 s. A guest stopped by signal makes the next
  boot check the disk (149 s once). Early in boot, CurApName holds 0xff
  bytes.
- Test-harness fault, not the JIT: one JIT boot seemed to reach the
  Finder in 0.8 s. An earlier script had been stopped with
  `ssh host 'pkill -f NAME'`, which also killed the remote shell (its own
  command line matches) and left that script's emulator running with the
  same testctl port and disk. The new emulator could not bind the port
  (testctl only logs that), so the old one answered. Times taken while
  it ran are left out above. The shared disk file was also replaced
  while it had the file open; the disk has since been refreshed from the
  clean copy. The start script now refuses when the port
  is listening or the disk is open (`ss`, `fuser`); use
  `pkill -f '[N]AME'` in such commands.
- The JIT is shared with macOS, not forked. Its only Apple-only code is
  the code-cache layer, jit-target-cache.hpp. Its non-Apple path, from
  macemu-jit before the macOS W^X handling was added, works on Linux as
  it is: an RWX mapping and a DC CVAU / IC IVAU loop. Every instruction the JIT emits is
  ARMv8.0 base or AdvSIMD, so nothing needs a HWCAP check.
- CTR_EL0 on the Pi is 0x9444c004: 64-byte instruction and data lines;
  IDC=1, so the DC CVAU clean is not needed for instruction fetch to
  see new code; DIC=0, so IC IVAU is. The non-Apple flush loop used a
  fixed 64-byte step, which would miss lines on a core with smaller
  lines; since 2026-12-11 it steps by CTR_EL0's line sizes (see "Cache
  lines from CTR_EL0" below). `jit_sync_written` falls back to flushing the
  whole used cache after 256 written ranges; on Linux that is a
  line-by-line loop over megabytes (not measured).

Networking and sound (2026-12-10), with the JIT off and on:

- `ether slirp`: the TCP/IP control panel (Ethernet, DHCP) shows
  10.0.2.15, mask 255.255.255.0, router 10.0.2.2, name server 10.0.2.3,
  slirp's addresses. No change was needed. The `NATIVE_ETHER_OPEN`,
  `_CLOSE`, `_WPUT` and `_RSRV` cases in the glue pass guest addresses
  on as host pointers, which would be wrong under direct addressing, but
  nothing reaches them here: Unix and macOS builds set
  `USE_ETHER_FULL_DRIVER`, so the DLPI driver runs in the guest
  (EthernetDriverFull) and calls the host only through the `AO_*`
  functions, which convert addresses. The stub driver that calls them
  is the BeOS one. The `ether_defs.h` structures read 32-bit guest
  pointers as host pointers too, so that path would need more than the
  glue to work with an offset.
- Sound: SDL's PipeWire driver (`SDL_AUDIO_DRIVER=pipewire`). The Pi has
  no output device in use (both HDMI ports disconnected, no other
  card), so PipeWire's default is its `auto_null` fallback, whose monitor
  records nothing. A temporary null sink (`pactl load-module
  module-null-sink`, unloaded afterwards) was recorded instead while the
  Sound control panel played Sosumi and SimpleBeep: peaks of 32768 and
  25500, silence between. Silent until Built-in was selected under
  Output: the test disk had none, as AGENTS.md warns.

RAVE and OpenGL on the GPU (2026-12-10). The Pi's Vulkan drivers are
Mesa 26.2.7's V3DV (V3D 7.1.7, Vulkan 1.3) and llvmpipe; SDL's GPU API
takes V3D by default (`SDL_LOGGING=gpu=info` names the device). It
needs a video driver: with none (no `DISPLAY`) it finds no backend; with
`SDL_VIDEO_DRIVER=offscreen` it makes a Vulkan device without a display,
so the runs below were headless.

- `tools/rave/gputest`: all checks pass on V3D, and on llvmpipe
  (`VK_DRIVER_FILES` set to its ICD file).
- `tools/gl/gltest`: 0 of 67 checks failed on V3D.
- `tools/sdlcap` under Xvfb: 0 failures, after it learnt X11 and Wayland
  window handles (it knew only Cocoa's and Win32's). Xvfb has no window
  manager, so this says SDL took the calls, not that they worked.
- The plain test program of `tools/gl/mkgltest.py` (on the macos86
  branch, not on main; run from a copy) on 9.0.4 with the JIT, with this
  tree's OpenGL and RAVE plug-ins: the window's edges are (0, 64, 128)
  and its centre grey, as the program's notes say. 22,167 swaps in its
  20 s, about 1,100 a second.
- Quake III demo, on a copy of the Quake disk used for the JIT timings, with this
  tree's plug-ins, window mode 1024×768, JIT, `nosound`: `timedemo`
  demo001 ran 1346 frames in 67.5 s and 67.6 s, 19.9 fps (n=2, fresh
  disk copies), drawn correctly (screenshot mid-demo). A run with
  `top` and `perf` sampling during the map's loading gave 18.4 fps. On
  the Mac, main's build gives 47.9–55.3 fps on the same disk and demo
  (runs from the JIT work, not yet in this log).
- Where the time goes, sampled 40 to 60 s after the keys (the map loads
  for about 20 s, so this is the demo itself): the emulator thread used
  81% of a core and the redraw thread 9.5%, so the emulator waits about
  a fifth of the time; `perf` sees only time on the processor, so this
  does not say whether those waits are for the GPU. In a 15 s `perf`
  sample: Mesa and the V3D driver 3%; generated code 14%;
  `jit_sync_written` (guest stores over compiled code: Quake III
  compiles its game code to PowerPC) 9%; the block lookup
  (`ppc_jit_aarch64_compile`, `jit_compile_block`) 9%; the interpreter
  5%; per swap, the copy of the picture into the guest's screen
  (`memcpy` 10% across both threads, `present` 4%) and the window's
  visible region (`and_region`, 4%); in the redraw thread, `memcmp` 7%.
  glibc picks `__memcpy_generic` on this core. The sample during the
  loading was much the same, with more lookup (14%) and less
  `jit_sync_written` (3%).
- Graphing Calculator's Surfaces demo through the RAVE plug-in (`rave
  true`, the bench below otherwise, JIT, n=1): `RAVE_LOG` says every
  draw context is "drawn by vulkan"; 53.2 and 44.4 f/s in the two
  windows, against 27.6 and 23.2 f/s for Graphing Calculator's own
  drawing on the Pi. The picture is right (shaded, checkered surface).

Wayland and XWayland (2026-12-10). The Pi had no desktop session to run
on: only the display manager's greeter (on X11), no one logged in, and
neither HDMI port connected. Starting one would have meant a password or
a change to the display manager, so the emulator ran instead in a
compositor of its own: labwc 0.20.2 with wlroots' headless back end
(`WLR_BACKENDS=headless`, GLES2 renderer on V3D), its socket in a
runtime directory of its own, so that the system's wayvnc, which looks
in the active seat user's `/run/user`, could not attach to it. The
output was set to 1920×1080 with `wlr-randr`, and pictures of it taken
with `grim`. The GL test VM (plain test program, JIT, `rave` and
`opengl` on) in window mode 1024×768:

- Natively on Wayland (`SDL_VIDEO_DRIVER=wayland`, no `DISPLAY`): boots
  to the test program in 26.3 s; the compositor's picture shows the
  window with labwc's title bar and the program's triangle drawn.
  Vulkan on V3D for the guest's GL, SDL's `opengl` renderer (EGL) for
  the window. About 900 changes of the guest screen a second (one 2 s
  count). At labwc's first output size, 1280×720, the guest's screen
  came out 1024×720: the window is cut to fit the display.
- Through XWayland (`SDL_VIDEO_DRIVER=x11`, `DISPLAY` labwc's `:1`):
  the same, about 1,000 a second (one 2 s count). labwc logged a few
  X window manager errors as the window closed.

A physical display is still untried.

Speed: the Graphing Calculator bench as in the Windows notes, but at
1024×768 and with the window not zoomed (the offscreen limit). Graphing
Calculator starts from Startup Items; after 25 s, Demo > Surfaces;
after 15 s, two 10 s counts of frames. Fresh disk copy each run. On
the Pi, runs alternated interpreter, JIT, interpreter, JIT, on the
binary of 119524c8; on the Mac, the same bench with a normal window in
the background.

| Host, mode | Boot to Graphing Calculator | Window 1 | Window 2 |
|---|---|---|---|
| Pi, interpreter (n=2) | 21.6–21.8 s (22.8 s CPU) | 25.0 f/s, 36.3–36.5 ms CPU a frame | 26.6 f/s, 33.7–34.1 ms |
| Pi, JIT (n=2) | 25.5–26.1 s (26.8–27.5 s CPU) | 27.6 f/s, 32.4–32.6 ms | 23.2–23.5 f/s, 38.0–38.4 ms |
| Mac (M-series), interpreter (n=1) | 17.6 s | 36.4 f/s, 18.1 ms | 40.3 f/s, 17.5 ms |
| Mac, JIT (n=2; one on a build with lookup counters) | 16.3–16.7 s | 53.8–54.9 f/s, 11.8–11.9 ms | 50.6–50.7 f/s, 12.7–12.8 ms |

Earlier JIT runs on the Pi (n≈4, some under `perf`) gave 24.2–27.5 and
22.3–26.6 f/s, and 25.5–26.1 s to boot. On the Mac the JIT is about 1.5 times the interpreter in the
demo. On the Pi it is 10% faster in the first window, 12% slower in the
second, and 4 s slower to boot. From `perf` on the Pi:

- The block lookup after every return to the dispatcher
  (ppc-cpu.cpp, `ppc_jit_aarch64_compile`, then `jit_compile_block`,
  which looks up the same PC again) takes about 14% of the CPU in the
  demo and 25–30% during boot.
- Counters (temporary, not committed): about 1.7 billion lookups by the
  end of boot on the Pi, and 1.57 billion on the Mac, so the count is
  the same and the difference is the cost of each one. The hash chains
  are short: 1.54 steps a lookup on average, at most 9 to 10. A better
  hash (xor-folding the high bits) changed nothing. The cost is the
  call rate (1.7 billion in a boot of about 26 s, some 65 million a
  second) and, likely, cache misses on the A76's 512 KB L2 and 2 MB L3
  (not measured).
- The FP load and store helpers (`sheepshaver_jit_fp_load` and
  `_store`, with their `access_valid` checks) take about 10% in the
  demo, and `mathlib_fpclassify` 4%.
- The redraw thread's `memcmp` in `update_display_static_bbox` takes
  8%.
- On the Mac, during the demo, about 4.5 million lookups a second found
  no block, while only about 2,300 blocks a second were compiled. So
  most of those PCs go to the interpreter each time. Not yet explained;
  worth checking which PCs they are.

Leads for the JIT's owner: a small direct-mapped PC-to-code table
checked before the hash, or an inline lookup in the code emitted for
indirect branches; one lookup per dispatch instead of two; inline FP
loads and stores.

### 4 KB pages and the offset (2026-12-10)

All the Linux figures above were taken at the offset 0x400000000000.
configure.ac now defaults to 0x4000000000 (256 GB) on Linux AArch64.

- Why: a kernel with 4 KB pages and three levels of tables gives a
  program 39 bits of address space (512 GB), and 0x400000000000 lies far
  outside it. The Pi 5 ships such a kernel (`kernel8.img`) beside the
  default 16 KB one. Linux puts the program from 2/3 of the space
  upwards (0x55_5555_5000 with 39 bits) and the libraries and stack near
  the top, so 0x4000000000 to 0x4100000000 stays clear on both kernels.
  One build now serves both. `--enable-addressing=direct,OFFSET` still
  picks another offset at configure time; there is no run-time choice,
  as the JIT builds the offset into its code.
- The default kernel (16 KB pages, 47 bits), new offset: the JIT
  self-test passes (0 of 25 failed); both the interpreter and the JIT boot
  to the Finder. `/proc/PID/maps` with the JIT: from 0x4000000000 to
  0x4100000000 only the guest's ranges, the JIT's code cache and two
  SysV shared-memory segments; nothing below; the program next, at
  0x5556_3390_0000.
- Speed, same kernel, Graphing Calculator bench as above, JIT,
  alternating old and new offsets, one binary each:

  | Offset | Boot to Graphing Calculator | Window 1 | Window 2 |
  |---|---|---|---|
  | 0x400000000000 (n=3) | 25.5–25.6 s | 26.7–27.6 f/s | 21.7–26.7 f/s |
  | 0x4000000000 (n=3 boots, n=2 counts) | 25.5–26.3 s | 27.5 f/s | 23.6–26.1 f/s |

  No difference beyond the spread. In the third new-offset run the
  harness's click on the Demo menu missed, so it has no counts.
- The 4 KB kernel, without rebooting the Pi: its `kernel8.img` booted
  as a KVM guest on the Pi (QEMU 10.0, `-M virt -cpu host -accel kvm`,
  2 CPUs, 3 GB at first and 4 GB for the timings, no network), from an
  initramfs holding busybox, the emulator, its libraries, the ROM and a
  disk image (window mode, `sdlrender software`, SDL's offscreen video,
  no sound). Results:
  - page size 4096. A test program maps configure's guest ranges at
    each offset: 0x400000000000 fails (ENOMEM), 0x4000000000 succeeds;
  - JIT self-test: 0 of 25 failed;
  - both builds' maps at 0x4000000000, 0x4010000000 and 0x4050000000,
    the stack near 0x7f_dd48_0000;
  - boot to the Finder (testctl, polled every second), each boot from
    its own copy of a cleanly shut-down disk, compared byte for byte
    with it before the boot; HFS attributes 0x0100 ("unmounted
    cleanly") before and after every run; clock set to the host's;
    interpreter and JIT alternating:

    | Build | Finder | Shut down | Pictures |
    |---|---|---|---|
    | Interpreter (n=2) | 15, 16 s | first try, status 0 | Finder, no dialog |
    | JIT (n=2) | 19, 19 s | first try, status 0 | Finder, no dialog |

    The JIT is 4 s (about 27 %) behind the interpreter, the same ratio
    as on the 16 KB kernel natively (13.3–14.5 against 17.2–18.4 s,
    "Linux arm64" above), so nothing in it is particular to 4 KB pages.
    `SS_JIT_STATS` from boot to shutdown, alike in both JIT runs: about
    141,000 compiles, one full flush (the block table reached 100,000
    blocks), no range flushes, 6,800 ranges over code invalidated and
    2,400 stores over code caught.
  - Corrected: the first runs gave the JIT 164 and 165 s. That was a
    guest disk check, not the JIT. The old script gave both builds one
    disk, and the interpreter's run before each JIT run was killed when
    its scripted Shut Down missed; a killed run leaves the volume
    marked in use (attributes 0x0900, bit 11 set), and the next boot
    checks it.
  - Harness faults found on the way. The guest's root tmpfs is half its
    memory and already held the 1 GB clean image, so the per-run copy
    ran out of space (truncated, though the guest still booted), the
    emulator's standard error came out empty and testctl's pictures
    failed. The copy and the logs now go on a tmpfs of their own.
  - The missed Shut Down: in the first emulator run of each KVM boot
    with the guest clock left at 1970 (3 of 3; later runs 0 of 3),
    neither Special > Shut Down nor the power key and Return reached
    the guest within 60 s each. The guest was running, and CurApName
    was a 24-character name beginning "Find b", probably Find by
    Content's indexing (a guess). With the clock set to the host's: 0
    misses in 7 runs. The script now sets the clock, copies the disk
    fresh for every run, and kills only after both tries miss.

  Not tried on the 4 KB kernel: the GPU, sound, networking and a
  display, and the Pi itself booted on it.
- When no renderer can be made, the emulator quits silently with
  status 0. On Linux `video_sdl3.cpp` asks SDL for its `opengl` renderer
  unless `sdlrender` is set; in the KVM guest there is no GL, window or
  renderer creation fails, and the driver returns without a message.
  `sdlrender software` got round it. Since 2026-12-11 it prints SDL's
  error (see "A message when the window cannot be made" below).
- Crash data on the Pi: `core_pattern` is plain `core` (no
  systemd-coredump), so with `ulimit -c unlimited` a core lands in the
  working directory. The test scripts start each emulator through a
  wrapper that records the pid and the exit status, keeps each run's
  standard error, notes the emulator's own `SIGSEGV` report (it then
  quits by itself, with no core) and, after a signal, prints
  `gdb -batch -ex 'thread apply all bt'` from the core. No emulator
  crashed in this work.

### SDL2 builds beside SDL3's headers (2026-12-10)

`rave_gpu.cpp` chose SDL3 by whether `<SDL3/SDL.h>` exists
(`__has_include`), not by the build's `USE_SDL3`, as `gamepad.cpp` did on
the gamepad branch. It now includes SDL3 only under `USE_SDL3`, and tests
SDL's version inside that: with no SDL header, `SDL_VERSION_ATLEAST` is
not a macro, and `defined(...) && SDL_VERSION_ATLEAST(3, 2, 0)` is a
preprocessor error in GCC. No other source tests SDL by header (the tools
`sdlcap`, `gputest` and `gltest` are SDL3 programs). An SDL2 build also
met `SDL_GetTicksNS` in `HandleInterrupt` (sheepshaver_glue.cpp), an SDL3
call since the 4 ms event pump; SDL2 and 1.2 now use `SDL_GetTicks`.

Raspberry Pi 5, Debian 13, kernel 6.18 (16 KB pages), SDL 2.32.4 and
3.2.10 development files both installed:

- SDL2 build (`./autogen.sh` without `--with-sdl3`; config.h has
  `USE_SDL2`, no `USE_SDL3`): links, against `libSDL2-2.0.so.0` only,
  with no SDL GPU symbols. Under Xvfb (SDL's x11 driver), each from a
  fresh copy of the clean disk: the interpreter at the Finder in 14.6 s,
  the JIT in 17.6 s (n=1 each); both shut down from the guest, status 0,
  the volume clean after (0x0100).
- The same tree with the old `rave_gpu.cpp`: the link fails, 58
  undefined references to SDL3's GPU calls.
- SDL3 build, rebuilt with both changes: 34 SDL GPU symbols in the
  binary.
  Graphing Calculator's demo through the RAVE plug-in (JIT, n=1):
  `RAVE_LOG` has all 8 draw contexts "drawn by vulkan" (V3D); the second
  window 38.9 f/s with a shaded surface. The first caught the demo still
  typing its equation (0 f/s), a timing of the harness.
- Mac, Release build of both changes: `SS_JIT_SELFTEST=1` 0 of 25
  failed; 9.0.4 at the Finder in 11–13 s with the JIT (n=3); 34 SDL GPU
  symbols in the binary. Shut down with the power key and Return: 2 of
  3 left at once. The other, the second boot of one disk copy, stayed in
  the shutdown for over 4 minutes: the Finder's desktop and menus gone,
  Ticks running, the emulator's main thread at 100% of a core with 45%
  of `sample`'s samples in `jit_compile_block`. It was killed. Probably
  a JIT matter (a guess), and not these changes: an SDL3 build compiles
  the same code as before them. Not followed up.

### Cache lines from CTR_EL0 (2026-12-11)

The non-Apple code-cache flush in `jit-target-cache.hpp` stepped by a
fixed 64 bytes. It now steps by the data and instruction line sizes in
CTR_EL0 (DminLine, bits 19:16, and IminLine, bits 3:0, each log2 of the
line in 4-byte words), read once at the first flush. Linux lets user
space read CTR_EL0, and where cores differ it gives the smallest lines
of any. macOS uses `sys_icache_invalidate` and compiles none of this.

- Raspberry Pi 5, Debian 13, kernel 6.18 (16 KB pages):
  - A scratch test of the header (rewrite `mov w0,#n; ret` across 1 MB,
    flush, call) read 64-byte data and instruction lines: 1,417,000
    calls, 0 stale.
  - `SS_JIT_SELFTEST=1`: 0 of 25 failed (n=2, two builds).
  - 9.0.4 with the JIT, each from a fresh copy of the clean disk: at the
    Finder in 17.3, 17.3, 17.3 and 16.8 s (n=4, two builds; earlier
    17.2–18.4 s). Each shut down from the guest, exited with status 0,
    and left the volume clean (0x0100).
- Mac, Release build with this and the next change: `SS_JIT_SELFTEST=1`
  0 of 25 failed; 9.0.4 with the JIT at the Finder in 13 s (n=1), shut
  down with the power key, volume clean.

### A message when the window cannot be made (2026-12-11)

When SDL could not make the window, the renderer or the texture,
`video_sdl3.cpp` quit with no message (see "4 KB pages and the offset").
It now prints why on standard error, for example:

    ERROR: Cannot create the SDL renderer: nosuchdriver not available. The sdlrender pref picks another render driver, such as "sdlrender software".

On macOS it also shows the text in SDL's message box, since an app
opened from the Finder has no visible standard error.

- Renderer, forced by `sdlrender nosuchdriver` in a scratch VM's prefs,
  normal builds:
  - Pi (offscreen video): the message, then exit in 0.13 s.
  - Mac: the message on standard error, and the box up: `sample` had the
    main thread in `-[NSAlert runModal]` under `VideoInit`. The front
    app was the same before and after, but the screen was locked, so
    whether the box takes focus from an active app is not known. The
    process was killed after the check.
- Window and texture, forced in a scratch copy of the source on the Pi
  (the object destroyed as soon as it is made, SDL's error set), built
  and run there, then deleted: each prints its message.
- Normal runs are unchanged: the Pi's JIT boots above; on the Mac the
  renderer is still metal.
- Left as they were: a mode change in a running guest that fails prints
  this message and then "Cannot open Mac window.".

Later the same day, as a run from a script waiting at a modal box is a
regression for the test VMs and agents, which all use `nogui true`:

- The box shows only when the GUI is in use, `!PrefsFindBool("nogui")`,
  the rule main_unix.cpp's `use_gui` follows when no `--nogui` argument
  is given. Standard error gets the message either way. A `--nogui`
  argument does not set the pref, so it alone does not stop the box.
- A failure in `InitAll` (VideoInit among others), before the guest
  runs, now exits with status 1: `Quit()` exits with a status that only
  that path sets. Every other `goto quit` in `main` (SDL, prefs, ROM,
  memory) still exits with 0; each prints its own message.
- Pi, `sdlrender nosuchdriver`: the message, exit status 1, in 0.13 s.
  Two JIT boots with this build (16.8 and 24.5 s to the Finder; the
  second an outlier, n=1) shut down from the guest with status 0, the
  volume clean.
- Mac, Release build of 9527cc3d, run directly in the background with
  `nogui true` and `sdlrender nosuchdriver`: no box; the message on
  standard error; the process exited by itself within 1 s, status 1
  (n=1). The same build booted 9.0.4 with the JIT to the Finder in 11 s,
  with the metal renderer, and shut down from the guest with the volume
  clean (n=1; started with `open`, so its exit status was not seen).

Open on Linux:

- A physical display: untried. The Pi had no desktop session (greeter
  only, no monitor); Xvfb, the offscreen driver, and Wayland and
  XWayland in a headless labwc so far.
- 4 KB pages: the offset is now 0x4000000000, which fits 39-bit
  addresses. Tested only with the Pi's 4 KB kernel as a KVM guest
  (self-test, boot to the Finder, interpreter 15 s and JIT 19 s; see
  above), not on a Pi booted on it,
  and without GPU, sound or display there. Code that uses the host page
  size: the offset test in configure.ac, vm_alloc, `SheepMem::Init`
  (main_unix.cpp), `sheepshaver_jit_page_mapped` (mincore) and the JIT
  code-cache mapping. The JIT's own page tables count guest 4 KB pages
  and do not depend on the host. VOSF is off in this build.
- SDL2 builds (`video_sdl2.cpp`) still quit with no message when no
  renderer can be made.
- `SS_JIT_SELFTEST=1` fails 4 of 33 since main's floating-point cases:
  the NaN sign of fnmadd depends on the multiplicand order GCC picks.
  See "Merge of main into linux-arm64" below.
- Seamless mode on Linux (out of scope here): under X11, SDL3 can place
  borderless windows and read the global pointer, so the macOS design
  should carry over. Under Wayland, clients cannot place their own
  windows or see global coordinates, so it would need XWayland or a
  compositor-specific protocol. Neither tried.

### Merge of main into linux-arm64 (2026-12-11)

Main 48bb55a2 merged into linux-arm64, 90 commits: jit-perf,
seamless-fixes, frame-present and the arm64 spinlock. One file
conflicted:

- `testctl.cpp`: both sides had added the same block of stand-ins for
  builds without SDL3 video or seamless mode (b69cf437 here, fb59a25e on
  main). Main's block is this one plus three more (`VideoMouseHotkey`,
  `VideoHostCursorShown`, `seamless_canvas_shot`), each under the
  opposite of its definition's condition in `video_sdl3.cpp`. Kept
  main's, once; this branch had no other change to the file.

Merged without a conflict, and read afterwards:

- `video_sdl3.cpp`: `video_setup_failed()` is still called on the
  window, renderer and texture failures, beside main's frame-upload
  changes.
- `sheepshaver_glue.cpp`: main's `dump_word_readable()` already declares
  mincore's vector `unsigned char` off Apple, as
  `sheepshaver_jit_page_mapped()` does here.
- Unix `sysdeps.h`: main's test-and-set for other CPUs
  (`__sync_lock_test_and_set`, released by `__sync_lock_release`) now
  gives Linux on AArch64 a spinlock, which it lacked.
- Both `configure.ac`: main adds a CoreVideo framework check, which does
  nothing on Linux. No new source files, so `Makefile.in` needs nothing.
- AGENTS.md, README.md, COPYRIGHT and PLAN.md: each side's text kept;
  no heading doubled.

Checks on the merged head (4cac73f5), Raspberry Pi 5, Debian 13, kernel
6.18, 16 KB pages, 14:34 to 14:45:

- configure regenerated (`./autogen.sh --with-sdl3 --with-gtk=no`), a
  clean build: no errors, the JIT built in.
- Two JIT boots to the Finder from fresh copies of the clean 9.0.4 disk,
  offscreen video: the Finder in 9.6 s both times; shut down from the
  guest, the volume clean, exit status 0.
- `SS_JIT_SELFTEST=1`: 4 of 33 failed, exit status 1. Before the merge
  this branch had 25 cases and passed them all on the Pi; main brings
  eight more, with the compiled floating-point arithmetic. The four are
  its floating-point cases, one routine run interpreted and
  compiled under four FPSCR settings. All four stop at the same
  instruction, `fnmadd f0,f7,f8,f1` (fc070a3e), with frA a quiet NaN
  (7ff8000000001234), frC a signalling one (7ff0000000005678) and frB
  1.5. Interpreted fff8000000005678, compiled 7ff8000000005678; FPSCR
  the same.

The cause. The interpreter's fnmadd is `-mathlib_fmadd(x, y, z)`, which
GCC compiles to one AArch64 FNMADD, as the JIT emits. FNMADD negates its
first multiplicand (Rn) and the addend before it picks a NaN, so the sign
of a NaN from a multiplicand depends on the register it is in. GCC puts
frC in Rn (`fnmadd d15, d31, d30, d15` with d31 frC, d30 frA, d15 frB,
in ppc-execute.o); the JIT puts frA there. The signalling NaN in frC
comes out negated from the interpreter only. The Mac passes the same
test, so clang presumably orders them as the JIT does (not checked: the
Release build keeps no local symbols). A throwaway patch on the Pi that
swapped Rn and Rm in the JIT's two FNMADD emits (fnmadd and fnmsub,
double) gave 0 of 33 failed, so nothing else in the self-test differs.
It was not kept: it would only move the mismatch to the Mac.

By the architecture description (not run on PowerPC hardware here), a
PowerPC gives neither: it takes frA's NaN first (then frB, then frC)
and leaves a NaN's sign alone in fnmadd and fnmsub. One way that does
not depend on the compiler: in both the interpreter and the JIT, negate
the fused result unless it is a NaN. Left to the JIT track.

### Merge of main 527f7d1e into linux-arm64 (2026-12-11)

Main 527f7d1e (the Windows 11 host track, 8 commits) merged into
linux-arm64 as 3398772d. Three files conflicted, all text: the host
table in AGENTS.md and the build note in README.md take this branch's
Linux lines and main's Windows ones; PLAN.md keeps both new sections.
Read afterwards: main's `ppc-cpu.cpp` moves `<fenv.h>` inside
`PPC_A64_JIT_VERIFY`, where its only uses are; `video_sdl3.cpp`,
`seamless.cpp` and `seamless_host.cpp` merged without a conflict.

Checks on 3398772d:

- Raspberry Pi 5, Debian 13, kernel 6.18, 16 KB pages: configure
  regenerated and a clean build, no errors. `SS_JIT_SELFTEST=1`: 4 of 33
  failed, the same four as after the last merge (`fnmadd f0,f7,f8,f1`,
  interpreted fff8000000005678, compiled 7ff8000000005678). Branch
  `fp-nan-sign` fixes them. One JIT boot from a fresh copy of the clean
  9.0.4 disk, offscreen video: the Finder in 9.6 s; shut down from the
  guest, exit status 0, volume attributes 0x0100 before and after.
- Mac (Apple silicon): the arm64 Release build succeeds. Not run.

### Windows 11 host track (branch `windows11`, 2026-12-10)

Goal: SheepRazor on the Windows 11 test machine, booting 9.0.4, then
seamless mode, then RAVE and OpenGL on the host GPU.

**First built on the Mac only.** The test machine's SSH port timed out
for most of the day, so the build and design below were made and checked
on the Mac. When SSH came back the same evening it ran there: see "On the
machine" below.

**Cross-build from the Mac.** Homebrew's mingw-w64 (i686, GCC 16.2)
and SDL's SDL3 3.4.22 MinGW package, with `aclocal` given a stub for
`AM_PATH_GTK_2_0` (AGENTS.md has the steps). This toolchain uses SJLJ
exceptions, so the executable needs `libgcc_s_sjlj-1.dll` beside it
with `SDL3.dll`, and that DLL needs the toolchain's 32-bit
`libwinpthread-1.dll` too. Without the last, Windows loads a 64-bit copy
found on the path and stops with "The application was unable to start
correctly (0xc000007b)". The native MSYS2 build of 2026-12-08 needed
`libgcc_s_dw2-1.dll` and `libwinpthread-1.dll`.

**Main did not link for Windows.** `testctl.cpp` calls
`SeamlessFakeLayout`, `seamless::HostOverlayShot` and
`seamless_set_fake_extra`, which are compiled only with
`ENABLE_SEAMLESS`, and the Windows build did not define it. It now does
(with SDL3), and builds `seamless_host.cpp` and a new
`src/Windows/seamless_windows.cpp`, the Win32 counterpart of the Cocoa
helpers in `utils_macosx.mm`. The executable is now `SheepRazor.exe`,
and the Windows strings say SheepRazor.

**How the Win32 side works.** On macOS a window's shape only decides
where it takes clicks (SDL sets `ignoresMouseEvents` from it on each
mouse move); what shows follows the pixels' alpha. On Windows SDL turns
the shape into the window's region (`SetWindowRgn`), only when the shape
is set, and the region decides both what shows and what is hit. So
there:

- the region alone decides; `set_mouse_ignore` does nothing;
- SDL gives an all-clear shape no region, which means the whole window,
  so `seamless_window_region` sets the region again from the shape after
  SDL, with `ExtCreateRegion` (SDL adds one span at a time with
  `CombineRgn`);
- the overlay's shape, written in place and never set again on macOS, is
  set again whenever a pixel of it changes; it starts clear rather than
  solid, and is never made solid while the button is held or a menu is
  open (it would show its transparent pixels over the whole display). A
  drag keeps reaching us through SDL's mouse capture;
- the host windows' shapes are not grown by a pixel all round: that
  pixel would show;
- the overlay is topmost while the emulator is the foreground process and
  hidden otherwise (what `hidesOnDeactivate` does on macOS), and is
  redrawn in full when it comes back, as on macOS;
- the guest screen is laid out in the work area, which leaves out the
  taskbar; there is no host menu bar to make room for;
- host window order is read from the z-order (`GetTopWindow`,
  `GW_HWNDNEXT`), counting this process's visible windows.

Threads: the windows are made and their messages pumped on the same
thread, as Win32 requires. On Windows the emulation runs on the main
thread (`main()` jumps to the ROM); `VideoInit` makes the overlay there,
`VideoVBL` makes the host windows, and `HandleInterrupt` calls
`SDL_PumpEvents` every 4 ms. The redraw thread only takes events off
SDL's queue.

Differences from macOS, expected from the code (the taskbar buttons
since seen; the rest not yet):

- a click in a background host window brings it forward at once; macOS
  waits for the guest. Fixing it needs the window procedure (answer
  `WM_MOUSEACTIVATE` with `MA_NOACTIVATE`), which SDL does not expose;
- a click outside the guest's windows while a guest menu is open goes to
  whatever is beneath, and the menu stays open in the guest;
- each guest window has a taskbar button;
- a drag outline that leaves the guest's windows may not show outside
  them, since the overlay is not made solid during the drag;
- when SDL resizes a shaped window it sets its own region again, which
  for an all-clear shape is the whole window, until our next region; for
  the overlay that is the next change of a pixel in it;
- Ctrl-F2 desktop mode (a full-screen Space) is macOS only.

Still unverified: the cost of setting the overlay's region (two
region builds and two copies of the overlay per change), and behaviour on
a display scaled above 100%.

**64-bit.** `./configure --host=x86_64-w64-mingw32 --with-sdl3
--disable-jit` against the package's `x86_64-w64-mingw32` folder
configures and links. Not run. The JIT's templates on Windows are the
32-bit precompiled ones, so such a build would have the interpreter
only. Nothing blocks on 64-bit for now.

**On the machine (2026-12-10, evening).** Windows 11 (10.0.26200), one
3440x1440 display, the owner signed in over RDP. The cross-built files
went over scp into a private folder there, with a copy of the 9.0.4 test
disk and the ROM. An SSH session sees no desktop, so the emulator was
started in the signed-in session by a scheduled task (`schtasks /create
... /it`, running a hidden script), its testctl port forwarded over SSH,
and the screen captured by a DPI-aware `CopyFromScreen` run the same way.

- `sdlcap.exe`: no failures. Three borderless transparent windows, each
  with its own `direct3d11` renderer (SDL's default there), placed where
  asked and shaped; native handles; raise without activating; move,
  minimise, restore. Placing directly below a sibling is not in SDL3, and
  input pass-through is not reported by SDL.
- Window mode, `jit false`: 9.0.4 boots to the Finder.
- Seamless mode: the guest screen is 3440x1392, the work area without the
  48-pixel taskbar. The control strip and Finder windows (opened with
  Cmd-N, Cmd-O through testctl) show as shaped host windows, each with a
  taskbar button, and Cmd-W takes the host window away.
- **Fault, fixed:** the host windows came out white, the right shape.
  `prefs_windows.cpp` makes `sdlrender software` the Windows default, and
  the software renderer does not draw into a transparent window. With
  `sdlrender direct3d11` they drew correctly. Seamless mode on Windows now
  ignores `software` from the prefs and lets SDL choose (Direct3D 11
  there); window mode keeps the software default.
- `hostcheck.py` takes `--hostlist CMD` for hosts other than macOS;
  `tools/guestwin/winlist.ps1` lists the emulator's windows front to back
  with their regions. Run in the session, it matched the guest with 1, 2
  and 3 windows, after Cmd-W, and with the overlay up. The two folder
  windows had the same rectangle, so for their order the titles in
  `winlist.ps1`'s list were compared with `guestwin.py`'s tree: the same.
- The active state: started from a task, the emulator is never the
  foreground process, so the overlay and guest menu bar stay hidden. To
  test it without taking focus from the person at the machine, testctl
  `debug active on` makes Windows treat the emulator as the foreground
  application. Then the overlay is topmost with a region of 3440x20, the
  menu bar alone, and the guest menu bar shows (File Edit View Special
  Help, the clock, Finder). Outside its region the overlay takes no
  clicks, since a window's region decides hit-testing.

Not tried there yet: clicks and drags in the guest windows (testctl
pointer commands, avoided while someone was at the machine), activation
by a real click and the raise order it gives, the
`WM_MOUSEACTIVATE` difference above, display scaling above 100%, and
RAVE and OpenGL in this build (the MSYS2 build of 2026-12-08 drew RAVE
through Direct3D 12 and Vulkan).

**Main merged in (2026-12-11).** `main` at 48bb55a2 (jit-perf,
seamless-fixes, frame-present, arm64-spinlock: 90 commits) was merged
into `windows11` with a merge commit. Two files conflicted:

- `SheepRazor/src/seamless/testctl.cpp`: both sides added a `debug`
  switch, `active` here and `space` on main. Kept both: `debug
  noraise|nooverlay|space|active on|off`, and main's header with the
  Windows note for `active` added.
- `tools/guestwin/hostcheck.py`: main counts only the windows of the
  emulator on the port (`--pid`, else lsof) and compares display by
  display; this branch added `--hostlist CMD`. Kept both:
  `host_windows(pid, hostlist)` runs the command when given, and with
  `--hostlist` no pid is looked up, since the port is then an SSH tunnel
  whose listener is not the emulator. The command chooses the windows.

PLAN.md, AGENTS.md, README.md, COPYRIGHT, `video_sdl3.cpp`, `seamless.h`,
`seamless.cpp` and `seamless_host.cpp` merged without conflict.

The dyngen rule held: between the merge base (7c5d0b18) and 48bb55a2,
`powerpc_cpu` gained member functions only (`invalidate_decode_cache`,
`add_icbi_line`, `pending_icbi_range`, `flush_pending_icbi_range`), no
data members; `powerpc_block_info` changed only in `intersect()`, a
function; `block_cache`, a member of `powerpc_cpu`, gained two static
members (`reach_back`, `reach_ahead`), which take no room in it. Nothing
moved, so the precompiled templates' offsets stand.

The merge did not build for Windows: main's `ppc-cpu.cpp` now
includes `<fenv.h>` for the JIT checker's `fegetround` and `fesetround`.
The Windows build has no `HAVE_FENV_H`, so `mathlib/ieeefp-i386.hpp`
declares the `FE_` names itself, and the header's macros turned them into
numbers: `ppc-cpu.o` failed. The include now sits inside `#if
PPC_A64_JIT_VERIFY`, its only user. The JIT checker build, the only one
that still includes it, was not built.

Checked after the merge and that fix, on the Windows 11 host. Nobody was
signed in there, so the earlier launch through a scheduled task on the
user's desktop was not possible. The emulator ran instead inside the SSH
session (session 0): a 1024x768 screen with no taskbar, not
interactive. The build at `bad9591c` was run the same way first, as the
baseline. Both reach the Finder (the low-memory `CurApName` reads
"Finder", and the guest screen matches) in:

- `screen win/1024/768` with `jit false`;
- the same with `jit true`, which runs the precompiled dyngen templates;
- `screen seamless`: `seamless` reports `space 0`, and `seamless
  displays` gives one 1024x768 display.

Host windows are unchecked since the merge. In seamless mode in session
0, `winlist.ps1` lists no host windows, before the merge as after, so
`hostcheck.py --hostlist` fails there with the Control Strip unmatched.
Yet the merged build's `seamless.log` shows a host window raised (at
14:47:41), so the emulator may have made windows that the lister cannot
see from that session. The cause is not established. The host-window
check needs a signed-in user.

On macOS, the merged content with that fix: the arm64 Release build
succeeds and `tests/seamless/run.sh` passes 4 of 4. No guest booted.

### Arithmetic NaN results and multiply-add zeros (branch `fp-nan-sign`, 2026-12-11)

**Found on Linux.** On the branch `linux-arm64`, after main was merged
in, the JIT self-test failed 4 of 33 on a Raspberry Pi 5. All 4 were
fnmadd with a signalling NaN in frC. The interpreter negated that NaN and
the JIT did not. The Mac passed.

The interpreter wrote fnmadd as `-(a * c + b)`. Both compilers turn that
into the host's FNMADD, which computes −addend − Rn × Rm. FNMADD negates
the addend and Rn before it picks a NaN, but not Rm. The old JIT put frA
in Rn and frC in Rm. The likely cause is that GCC gave the interpreter's
FNMADD the two factors the other way round, so a NaN in frC was negated.
That is inferred, not seen: the old binary's code was not disassembled,
and in a small test function GCC 14.2 and clang put the factors in the
same order.

**The rule.** From *PowerPC User Instruction Set Architecture, Book I*,
version 2.01. It has not been run on PowerPC hardware here.

- **Which NaN** (section 4.3.2, page 87): the result is frA if frA is a
  NaN. Otherwise it is frB, then frC. Otherwise, for an invalid operation
  such as infinity × 0, it is the generated quiet NaN,
  0x7FF8_0000_0000_0000, which is positive.
- **Quieting** (section 4.3.2): the NaN stored has its high fraction bit
  set, so a signalling NaN becomes quiet. Its sign and its other bits are
  kept.
- **Sign** (fnmadd and fnmsub, section 4.6.5.2, page 108): these are
  fmadd and fmsub with the result negated, but a NaN is not negated.
  - A quiet NaN keeps its sign.
  - A signalling NaN made quiet keeps its sign.
  - The generated quiet NaN is positive.
- **Single precision** (section 4.2.1, page 83): if a single-precision
  instruction gets an input that single format cannot hold, the result is
  undefined. A NaN with any of its low 29 fraction bits set is such an
  input. The tests use NaNs whose low 29 bits are zero.

**What AArch64 does instead.**

- **Which NaN:** FMADD, FMSUB, FNMADD and FNMSUB take a signalling NaN
  first, then a quiet one, each in the order addend, Rn, Rm. PowerPC
  ignores whether a NaN is signalling.
- **Sign:** FNMADD and FNMSUB negate operands before they pick, so the
  NaN's sign depends on its register.
- **infinity × 0 + quiet NaN:** ARM gives the default NaN. PowerPC gives
  frB.
- **Exact zero:** FNMADD rounds (−a×c) − b. That gives +0 where PowerPC's
  "round, then negate" gives −0 in round-to-nearest. Example: fnmadd with
  frA = 1.5, frC = 1.0 and frB = −1.5.

  Before this branch, double fnmadd and fnmsub gave +0 on the Mac in both
  the old JIT (FNMADD) and the interpreter (folded by the compiler into
  the host's fused instructions). The
  self-test compared the two, so it passed although both were wrong.

**What changed.**

The first version is described here; the same day it was extended to
fadd, fsub, fmul and fdiv and reworked to test the result instead of the
operands (below, "fadd, fsub, fmul and fdiv").

- **Interpreter** (`ppc-operations.hpp`). fmadd, fmsub, fnmadd, fnmsub,
  fnmadds and fnmsubs check their operands for NaNs first. They return the
  first NaN in the order frA, frB, frC, made quiet with its sign kept. If
  the fused result is a NaN, they return 0x7FF8000000000000. Negation is
  done through a `volatile`, so the compiler can no longer fold it into the
  host's negated instruction. The single-precision negated forms round to
  single first, then negate. fmadds and fmsubs share the double ops.
- **JIT** (`jit/aarch64/ppc-jit.cpp`, `emit_fp_arith`).
  1. FMADD computes A×C+B, or FNMSUB computes A×C−B.
  2. FCMP and FCSEL pick the NaN, in the order frA, frB, frC.
  3. ORR sets bit 51, which makes it quiet.
  4. FCSEL then chooses it over the fused result.
  5. fnmadd and fnmsub negate afterwards with FNEG, after the FCVT to
     single for the single forms. A NaN is not negated.
- **Self-test** (`sheepshaver_glue.cpp`). A second set, `fp-nan`, has 57
  operations.
  - Each of fmadd, fmsub, fnmadd and fnmsub, double and single, is run
    with a quiet NaN and with a signalling NaN of the other sign, in each
    operand position. The double forms use a negative signalling NaN and
    a positive quiet one. The single forms use the reverse.
  - Some operations have two or three NaNs at once.
  - infinity × 0 is run with and without a NaN addend.
  - The set runs in the same 4 FPSCR modes as the first set. Runs rise
    from 33 to 37.
  - Besides comparing the interpreter with the JIT, it checks the
    interpreter's NaN results against the rule above, and prints "FAILED
    the PowerPC rule" if one differs.

**Results.**

- **Mac** (Apple silicon, macOS 27.2): the branch merged with main
  527f7d1e gives `PPC-JIT-A64-SELFTEST: 0 of 37 failed`.
- **Raspberry Pi 5** (Debian 13, kernel 6.18, 16 KB pages, GCC 14.2): the
  build was `linux-arm64` with this branch's change, without main's
  527f7d1e.
  - Self-test: 0 of 37 failed, exit status 0.
  - Two boots with the JIT reached the Finder, in 9.0 s each, and shut
    down cleanly.

**fadd, fsub, fmul and fdiv** (the same day). The rule in section 4.3.2
covers every arithmetic instruction, not only the multiply-adds. For fadd,
fsub and fdiv the operands are frA and frB, for fmul frA and frC.

- **The fault.** AArch64's FADD, FSUB, FMUL and FDIV take a signalling
  NaN before a quiet one: with a quiet NaN in frA and a signalling NaN in
  frB, they return frB, made quiet. PowerPC returns frA. With two quiet
  NaNs ARM returns its first operand, and a compiler may swap the operands
  of a commutative add or multiply.
- **Red first.** Two new self-test sets (below) were run on the Pi before
  the fix, on this branch's head merged with `linux-arm64`. Both failed in
  all 4 FPSCR modes. The run after the fix overwrote that log; the values
  below were noted from it at the time.
  - `fp-nan2`: the rule check failed for fadd of a quiet NaN in frA and a
    signalling NaN in frB (`fadd f0,f29,f27`: the interpreter gave
    0xFFFA000000000000, frB made quiet; the rule wants frA,
    0x7FFC000000000000).
  - The interpreter and the JIT also differed for fadd of two quiet NaNs
    (`fadd f0,f29,f26`): the interpreter gave frB, the JIT frA. So GCC
    probably gave the interpreter's FADD its operands swapped (inferred
    from the result; the binary was not disassembled). This was a fault
    before this branch, which the old tests did not cover.
  - `fp-nan2s`: the same two cases failed for the single forms
    (`fadds f0,f26,f28` the rule check, `fadds f0,f26,f29` the
    comparison). Their values were not noted.
- **Interpreter.** Every arithmetic operation now keeps the host's result
  unless it is a NaN. It is a NaN exactly when an operand is one or the
  operation is invalid. Only then is the NaN chosen by the rule:
  `fp_nan_result(frA, frB, frC)` returns the first NaN, made quiet with
  its sign kept, or 0x7FF8000000000000. The multiply-adds work the same way
  now instead of testing their operands first, and a NaN is still not
  negated.
- **JIT, cheap on the common path.** Each operation is compiled as the
  host's instruction followed by `FCMP D0,D0` and `B.VS`: two
  instructions, the branch not taken unless the result is a NaN. The
  branch goes to a fix-up after the block's last exit, at most 12
  instructions:
  1. FCMP and FCSEL on each operand register, frC first and frA last, so
     the earliest NaN wins. D0 keeps the host's default NaN, PowerPC's
     too, when no operand is a NaN.
  2. ORR sets bit 51 to make it quiet.
  3. For the single forms, FCVT to single and back.
  4. A branch back past the rounding and the negation.

  The multiply-adds lose the operand select they had on every operation:
  10 instructions besides the FMADD (3 FCMP, 3 FCSEL, 3 FMOV and an ORR),
  and 2 more (FCMP, FCSEL) to keep fnmadd and fnmsub from negating a
  NaN. A block keeps a list of its fix-ups, one per arithmetic
  instruction, and ends early if their code would not fit in the cache or
  the first B.VS would be out of range. The FPRF dead-update pass is
  unaffected: a fix-up returns before the operation's FPRF update.
- **The other floating-point instructions** raise no question of order.
  Of those the JIT compiles, fmr, fneg, fabs and fnabs move bits, frsp
  has one operand, fsel selects, and fctiwz, fcmpu and fcmpo return no
  NaN. fsqrt, fres and frsqrte take one operand and go to the
  interpreter.
- **Self-test.** Two new sets of 37 operations, `fp-nan2` (double) and
  `fp-nan2s` (single, signs the other way). For each of fadd, fsub, fmul
  and fdiv:
  - a signalling NaN and a quiet NaN in each operand;
  - a quiet NaN in frA with a signalling NaN in the other operand;
  - the reverse;
  - two quiet NaNs, and two signalling NaNs, of different signs.

  Then 5 invalid operations: ∞ − ∞ by fadd and fsub, 0 × ∞, 0 ÷ 0 and
  ∞ ÷ ∞. `fp-nan` gains 2 multiply-adds with a quiet NaN in frA and a
  signalling NaN in frC, for 59 operations. With the 4 modes, the
  self-test now has 45 runs. Guests seldom take a fix-up, so only the
  self-test runs them. A set runs its 37 or 59 operations
  straight through, twice, with no branch between them, so one block
  holds dozens of fix-ups (a block stops at 512 instructions), and
  `fp-nan` mixes double and single forms in a block.
- **Results.**
  - Raspberry Pi 5 (Debian 13, kernel 6.18, 16 KB pages, GCC 14.2):
    commit e019a73d with `linux-arm64` applied, the tree compared file by
    file with that commit plus the patch.
    - Self-test: 0 of 45 failed.
    - Two JIT boots from fresh copies of a clean 9.0.4 disk reached the
      Finder in 9.6 s and 9.0 s and shut down cleanly.
  - Mac (Apple silicon, macOS 27.2), commit e019a73d:
    - Self-test: 0 of 45 failed, including fadd of two quiet NaNs, where
      frA is now chosen. It was not run red first on the Mac.
    - One hidden JIT boot from a fresh copy of a cleanly unmounted 9.0.4
      disk reached the Finder and shut down cleanly (volume attributes
      0x0100 before and after). That disk opens Graphing Calculator from
      Startup Items, and it drew its 3D graph.
  - Combined with `linux-arm64` (2026-12-11): 40bea268, the merge of
    `linux-arm64` ef7e9859 into this branch, which the pull request for
    this branch now builds on. Clean builds on both hosts.
    - Raspberry Pi 5 (Debian 13, kernel 6.18, 16 KB pages, GCC 14.2):
      self-test 0 of 45 failed, so the four fnmadd cases that fail on
      `linux-arm64` alone pass here. One JIT boot from a fresh copy of a
      clean 9.0.4 disk reached the Finder in 9.6 s and shut down cleanly.
    - Mac: self-test 0 of 45 failed. One hidden seamless JIT boot reached
      the Finder and shut down cleanly (0x0100 before and after).
    - On both, `fp`, `fp-nan`, `fp-nan2` and `fp-nan2s` passed in all four
      FPSCR modes. The self-test needs the JIT; in it the interpreter's
      results are checked against the rule as well as compared with the
      JIT's, so this covers the interpreter too.
- **Cost.** SRBench on the Mac, JIT on, hidden: main 527f7d1e against
  e019a73d, in 3 alternating pairs (main first, branch first, main first).
  - mandel, the floating-point kernel (fmul, fadd, fsub, fmadd), took
    2.187 to 2.200 s on main and 2.202 to 2.216 s on the branch: 0.7%
    longer on average, 0.5%, 1.1% and 0.7% in the three pairs.
  - The integer kernels moved by −0.6% (fib), +0.2% (dispatch) and 0.0%
    (crc), which is the noise. The whole run took 0.2% longer.
  - Provisional: three of the six runs started at a load of 3.1 to 4.6,
    on 10 cores.
  - Main has neither the fix-ups nor the earlier operand select, so this
    is the whole cost of following the rule.

**Not done.**

- **AltiVec.** The JIT compiles vaddfp and vsubfp (FADD.4S, FSUB.4S),
  vmaxfp and vminfp, and vmaddfp and vnmsubfp (FMLA, FMLS). The
  interpreter does the same operations with host float arithmetic. Their
  NaN results are the host's. The vector NaN rule is in the AltiVec
  manual, which has not been checked here. They are unchanged.
- **Other hosts.** The change was built only on arm64, with clang on the
  Mac and GCC on the Pi. It was not built for x86 or for Windows (MinGW).
  On those hosts the interpreter should now follow the rule. The dyngen
  JIT there has its own arithmetic, including an unfused `(x * y) + z`,
  in `ppc-dyngen-ops.cpp`, which is unchanged.
- Not run on PowerPC hardware.

## 4. Testing

- Unit tests for the core with fixtures captured from real guests: region
  decoding, mask building, snapshot diffing, mapping rules. No ROM or system
  software in the repository.
- Build and test scripts run locally on macOS, and on Windows over SSH.
- A scripted 9.0.4 scenario, run by hand on each host, with screenshots
  compared against expected output.
- Compatibility set, with the result recorded per application:
  - **TaskMaker**: a game, likely to do its own offscreen drawing and fast
    screen updates; the direct-drawing test.
  - **Kid Pix**: full-window painting, sound and animated effects.
  - **Graphing Calculator**: PowerPC-native with continuous redraw; the test
    for a covered window that keeps updating.
  - **Stickies**: many small windows with a non-standard window frame.
- Soak test for leaks and for mask drift after display changes and sleep.

Compatibility results on macOS, per-window mode, 2026-12-07. Input was
scripted through testctl; host and guest windows were compared after each
step and matched every time.

| Application | Result |
|---|---|
| Stickies | Works. Each note is a host window; typing, raising, dragging and the close dialog work. |
| TaskMaker 2.2.4 | Works at 256 colours (it refuses to run in colour at higher depths with its default memory). Notice, title, name and save dialogs and the game window all appear as host windows. Play itself was not tested. |
| Graphing Calculator 1.1 | Launches; its document window is a host window. Graphing and a covered, updating window were not tested. |
| Kid Pix Studio Deluxe | Installer runs, including the guest restart it asks for; host windows disappear during the restart and return after it. The launcher opens one window larger than the screen, which becomes a host window covering the display. The paint program stops with a sound error because the test VM runs with sound off; not tested further. |

Still to do from this list: play TaskMaker and paint in Kid Pix with sound
on, a continuously redrawing covered window in Graphing Calculator, the
soak test, and unit tests for mask building and the stacking rule.

## 5. Risks

| Risk | Mitigation |
|---|---|
| Real backing store proves impossible or works for few applications | Layer 1 always underneath; phase 1 prototype before committing |
| Redirected drawing breaks applications | Automatic per-application fallback; a pref to turn layer 2 off |
| Private Window Manager structures in 9.0.4 are not what the spike assumes | Extension uses public calls wherever they exist |
| No working toolchain for a guest extension | Phase 0 item; fallback is code injected by the emulator, as SheepShaver already does for drivers |
| SheepShaver or SDL3 does not work well on Haiku | Port and capability check at the start of M5; native Interface Kit front end as the fallback |
| SDL lacks a needed window capability on one host | Phase 0 capability check; platform shim for the gap |
| Wayland forbids client window placement | XWayland; native support investigated when Linux testing starts |
| Interpreter speed at display-sized resolutions | Measure in phase 0; cap guest resolution or scale 2x on high-DPI displays |
| Many shaped windows updating at 60 Hz is slow | Update only dirty windows; reshape only when a region changes |
| Applications that draw directly to the screen | Changed-area fallback in the mask, show-desktop toggle |
| Host and guest stacking disagree | Guest is the source of truth; host raises are forwarded |
| Host-driven move or resize glitches | Keep guest-driven drag as the fallback per host |
| Upstream divergence | New files, one compile-time switch, regular merges |

## 6. Out of scope for now

Basilisk II support, more than one guest display, and moving single guest
windows between virtual desktops.

## 7. Decisions

Settled:

- Base tree: kanjitalk755/macemu.
- Guest: 9.0.4 now; 8.6 and older later.
- Hosts: macOS and Windows first, Haiku x86-64 (your Haiku fork) second.
- Windows machine reached over SSH. No CI; builds and tests run locally.
- Compatibility set: TaskMaker, Kid Pix, Graphing Calculator, Stickies.
- SDL3 only where SDL is used.
- Per-window mode with guest decorations and mapped functions.
- Every window has, or appears to have, its own backing store; a guest
  extension is allowed.
- Collapse box minimises to the Dock or taskbar.
- One host application owns all windows at first; per-application ownership
  later.

Open questions: none blocking phase 0.
