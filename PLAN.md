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
| Windows build with MinGW and SDL3 | parked at the owner's request until macOS works. State: `SheepShaver.exe` builds with MSYS2 MINGW32 (installed through scoop) and SDL's own SDL3 MinGW package, since MSYS2 no longer ships 32-bit SDL. It starts, but booting the guest there is unverified. Source, build and a test VM are on the test machine. |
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
| Linux on X11 | 3 | yes | Expected to work through the SDL3 front end; tested when a host is available. |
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
- **Millions of colours only on the displays after the first** (built):
  they have no colour table on the host. The guest starts and resizes
  with the one depth.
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
- The guest's displays must be asked for with `displays N`; it does not
  follow the number of host displays at startup.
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
not affected.

With `frameskip 1` in the clone's prefs, the user found the pointer and
Quake "much better" (2026-12-10). The redraw thread then worked about 15%
of the time with Quake running, against about 2% at 8 with the guest
idle; the two are not a fair comparison. The idle CPU cost was not
measured: Quake was already running. README's starting prefs and AGENTS.md now set
`frameskip 1`.

Not yet checked: whether Quake's OpenGL output reached the window at
7.5 frames a second before, or only the pointer did.

Candidate fix: a default of 1 in this tree, after measuring the idle CPU
cost.

### Mac OS 8.6 as a guest: RAVE and OpenGL (branch `macos86`, 2026-12-10)

Goal: Mac OS 8.6 runs, and the RAVE engine and the OpenGL library load
and draw on the host GPU under it. Seamless mode on 8.6 is only noted
here, not fixed.

Media and ROM:

- Of the two 8.6 CD images on hand, `MacOS86.iso` is damaged. Its
  catalog lists normally, but the file contents are garbage: its Mac OS
  ROM file has no `<CHRP-BOOT>` header, its Finder is not a PEF file, and
  the guest stops at the floppy disk with a question mark. "Mac OS 8.6
  Internal Edition" is good. It is a bare HFS volume (no partition map)
  and boots with `bootdriver -62`.
- The ROM file the 9.0.4 VMs use (1,945,746 bytes) boots 8.6 as well.
  The 8.6 CD's own Mac OS ROM file is a different one (1,945,332 bytes)
  and is not needed. The installed 8.6 System Folder has no Mac OS ROM
  file, and SheepShaver does not need one.

Install: in `screen win/1024/768` with `frameskip 1`, onto a 1 GB sparse
file formatted on the host with `hformat -l "Macintosh HD"`, with the CD
as `cdrom` and `bootdriver -62`. The installer's standard install was
driven through testctl clicks and took about 3 minutes; then the Setup
Assistant was quit. So installing onto a volume made by `hformat` works
(README and AGENTS.md had it as untried).

What 8.6 has, compared with 9.0.4:

- The standard install includes QuickDraw 3D 1.6 (April 1999). Its
  "QuickDraw™ 3D RAVE" is byte for byte the file in 9.0.4: fragment
  "QuickDraw™ 3D Accelerator", version 0, exporting
  `QARegisterEngine` and `QARegisterDrawMethod`. So the RAVE plug-in
  needs no change for 8.6.
- Graphing Calculator 1.1 is the same build in both (data fork 469,476
  bytes, March 1999). In 8.6 it is in Apple Menu Items. It imports
  "QuickDraw™ 3D Accelerator" (9 symbols), not OpenGL.
- The standard install has no OpenGL. The CD carries "OpenGL 1.0" (May
  1999) as a separate installer in its Macintosh SW folder. Its Read Me
  asks for Mac OS 8.1 or later and lists OpenGLLibrary, OpenGLUtility,
  OpenGLMemory, OpenGLEngine and OpenGLRenderer. Its Easy Install also
  adds OpenGLRendererATI and ATI's drivers, and installs QuickDraw 3D 1.6
  again. The installer must have the Read Me file beside it, as on the
  CD; without it, it asks for a disk named "OpenGL Install". The CD has
  no OpenGL or RAVE sample programs.

RAVE on 8.6 (JIT on, window mode, both plug-ins copied in with
`hcopy -m` as on 9.0.4): the plug-in loads and `QARegisterEngine`
returns 0. Graphing Calculator's Surfaces demo draws through it:
`RAVE_LOG` shows every draw context "drawn by metal", the running demo
at about 2,300 triangles a frame past frame 1,200, and the saddle
surface draws with its checked texture and its axes.

OpenGL 1.0 against our library: Apple's 1.0 OpenGLLibrary has current
version 1, oldest compatible version 0, and the same 408 exports as
9.0.4's and ours. So our gl and agl calls need no change for 8.6.
Apple's OpenGLUtility (GLU) imports 24 names from OpenGLLibrary, the
same 24 in 1.0 and in 9.0.4. One of them is `glc_cc`, a data word that
our library exported as zeros. None of the 24 is a matrix call such as
`glOrtho` or `glMultMatrixd`, which GLU's own matrix functions need.
The guess was that GLU reaches those through `glc_cc` and would fail on
ours. It was right; see "GLU with our library" below.

GLU with our library (2026-12-10):

- `glc_cc` points to the current context's record. GLU passes the
  record's first word as the first argument of each call it makes
  through it, and from the record's fifth byte reads a pointer to a
  TVECT for each call. Through the record GLU calls glBegin, glEnd,
  glFrustum, glMultMatrixd, glNormal3f, glOrtho, glScaled, glTexCoord2f,
  glTranslated and glVertex3f. These are the matrix functions
  (gluPerspective, gluLookAt, gluOrtho2D) and the quadrics. Everything
  else (gluBuild2DMipmaps, the evaluators, gluErrorString) uses its
  imports.
- The record's order comes from Apple's own exports, which call through
  the same record: every one of the 336 GL 1.1 exports was matched, in
  the 1.0 library and in 9.0.4's.
  - Slots 0 to 335: the 336 GL 1.1 calls, sorted by name in ASCII order.
  - Slot 336: unused by any export.
  - From slot 337: glBlendColorEXT, glBlendEquationEXT,
    glLockArraysEXT, glUnlockArraysEXT, glClientActiveTextureARB,
    glActiveTextureARB, then the 32 glMultiTexCoord*ARB calls sorted by
    name.

  The two versions agree.
- A test program, `mkgltest.py --glu`, calls gluErrorString,
  gluNewQuadric, gluQuadricTexture, gluBuild2DMipmaps, gluPerspective,
  gluLookAt and gluSphere, and draws a turning textured sphere.
- **Before the change (9.0.4, ours):**
  - gluErrorString, gluNewQuadric and gluBuild2DMipmaps worked (seven
    levels, result 0).
  - gluPerspective then jumped to 0xfd00fffc, an address read from low
    memory through the zero `glc_cc`, with glFrustum's six arguments in
    f1 to f6.
  - The emulator itself then died: its report of the fault disassembles
    the code at the faulting address, and reading that unmapped address
    crashed in `dump_disassembly`. That is a separate fault, not yet
    mended.
- **A second fault:** gluBuild2DMipmaps saves the pixel-store state with
  glGetIntegerv and restores it afterwards. Our glGetIntegerv did not
  answer GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST, GL_PACK_SWAP_BYTES
  or GL_PACK_LSB_FIRST, so GLU restored GL_UNPACK_SWAP_BYTES from an
  unset variable (270355944 in one run). That turned byte swapping on for
  the program's later uploads.
- **The change:**
  - `mkgllib.py` makes `glc_cc` point to such a record in the library's
    data. The record's first word is 0. It is followed by 64 spare bytes,
    because Apple's record has more fields.
  - Each slot's TVECT points to a stub that adds 0x1000 to the call's
    number. Slot 336 returns 0.
  - The emulator (`GLDispatch`) sees the 0x1000, drops the first
    argument, and does the call as usual.
  - glGetIntegerv answers the four pixel-store values, and
    glPixelStorei keeps the LSB_FIRST ones.
  - `GL_LOG` lists the 16 values given to glLoadMatrix and
    glMultMatrix.
  - The new library needs the new emulator: under an older emulator,
    calls through the record do nothing.
- **Results** (JIT on, window mode, 30 s, the program in Startup Items,
  a fresh disk copy each):

  | Guest | GLU | Frames | Centre; 100 px left and right |
  |---|---|---|---|
  | 9.0.4, ours | 9.0.4's | 30,533 | (255, 255, 0); (0, 64, 128), (0, 64, 128) |
  | 8.6, Apple's OpenGL 1.0 with ours | 1.0's | 30,642 | (255, 218, 0); (0, 64, 128), (0, 64, 128) |

  - In both, `GL_LOG` shows:
    - `glFrustum(-0.552285, 0.552285, -0.414214, 0.414214, 1, 10)` for
      gluPerspective(45, 4/3, 1, 10);
    - for gluLookAt from (0, 1.5, 4), the rotation with columns
      (1, 0, 0), (0, 0.936329, 0.351123) and (0, -0.351123, 0.936329),
      then `glTranslated(-0, -1.5, -4)`;
    - 16 strips of 50 vertices a frame for the sphere;
    - seven glTexImage2D levels;
    - after the change, `glPixelStorei(0xcf0, 0)` on restore.
  - The sphere is drawn red and yellow checked, the program quits to the
    Finder, and the library unloads.

The CD images listed here (8.6, and the 9.0.4 one the VMs came from)
have no OpenGL program; the 9.0.4 Internal Edition on the share was
not listed, and the games that use OpenGL were kept out of these tests
until the user allowed the Quake III demo (below).
So `tools/gl/mkgltest.py` makes a program. It opens a 320x240 window,
turns a triangle on a blue clear for 20 seconds, and quits by itself;
its docstring says what the screen should show. It imports only
InterfaceLib and OpenGLLibrary. Results with it in Startup Items, JIT
on, window mode, 8 bits a channel, running 25 s:

| Guest | OpenGL | Frames | Edge, centre pixel |
|---|---|---|---|
| 9.0.4 | ours (Apple's other 9.0.4 files present) | 45,776 | (0, 64, 128), (86, 84, 85) |
| 8.6 with Apple's OpenGL 1.0 | ours, Apple's OpenGLLibrary moved out | 47,823 | (0, 64, 128), (85, 86, 84) |
| 8.6 without Apple's OpenGL | ours alone | 49,352 | (0, 64, 128), (85, 84, 86) |
| 8.6 with Apple's OpenGL 1.0 | Apple's software renderer, `opengl false` | not counted | (0, 63, 127), (85, 84, 85) |

In each of our runs `GL_LOG` shows the library loaded for the program,
every call with the arguments given, `drawable is 320x240`, then the
context and pixel format destroyed and the library unloaded. Apple's
renderer drawing the same picture checks the program itself.

Seamless mode on 8.6, noted from one boot with the test program and
not investigated further: the guest's screen follows the host display,
the program's window becomes a host window with the guest window's
rectangle, and our library draws into it, 46,112 frames in 25 s with
the same pixels. `hostcheck.py` found the two rectangles equal, but
failed the check on a window of another VM: it takes the windows of
every process named SheepRazor. After the program quit, the emulator
had one more host window, 368x24 at the bottom left of the screen;
by size and place it is the Control Strip, which 8.6 shows by default,
but `guestwin.py` did not list it.

Quake III Arena demo on 8.6 and 9.0.4 (2026-12-10, allowed by the user;
the game, version 1.11, copied from the user's 9.0.4 VM). It imports
OpenGLLibrary (87 names), OpenGLMemory (only `glmGetInteger`),
InputSprocketLib and DrawSprocketLib. No import library or symbol is
weak (the options byte and the symbol class bits are all clear). Clean
8.6 has no OpenGLMemory, so on 8.6 Quake needs Apple's OpenGL 1.0
installed beside ours, with Apple's OpenGLLibrary moved out. That is
read from the import table: Quake was not tried on 8.6 without 1.0.

The set-up for each run:

- The game and its `demoq3` folder in Startup Items, with the user's own
  `q3config.cfg` (mode 6, 1024x768 fullscreen, `com_maxfps 85`, intro
  skipped).
- An `autoexec.cfg` that turns sound off (the VMs run `nosound`) and sets
  `nextdemo` to `gfxinfo; condump q3td.txt; quit`. Version 1.11 opened
  `qconsole.log` only at quit, so the console dump is the record.
- The timedemo typed into Quake's console through testctl `key`:
  backquote, then `vstr td`, with `td` set to
  `com_maxfps 0; timedemo 1; demo demo001`.
- JIT on, window mode, `frameskip 1`, no `GL_LOG`, and a fresh copy of the
  disk each run. The two guests alternated.

On both guests the main menu draws at 1024x768 and demo001 plays with
its level, models and status bar; the game then quits to the Finder.
Quake reports:

- GL_VENDOR "SheepRazor", GL_RENDERER "SheepRazor OpenGL", GL_VERSION 1.1,
  and no extensions;
- `PIXELFORMAT: color(24-bits) Z(16-bit) stencil(0-bits)`;
- rendering primitives `multiple glArrayElement`.

`RAVE_LOG` was set in every run and no log was written, so Quake through
our OpenGL library never calls the RAVE engine.

| Guest | InputSprocket | demo001 timedemo, 1346 frames | Menu frames in 5 s |
|---|---|---|---|
| 8.6, Apple's OpenGL 1.0 with ours | 1.4.1 | 25.3 s, 53.3 fps; 24.8 s, 54.4 fps | 455, 455, 455 |
| 9.0.4, ours | 1.7.2 | 24.5 s, 55.0 fps; 24.8 s, 54.3 fps | 454 |

- The timedemo is the same on both guests within the spread between runs.
- A first 8.6 run is left out: it ran before `condump` was added, so its
  result line went nowhere. From Return to the Finder it took 37 s, like
  the others.
- Menu frames were counted with testctl `fps` on a row through the flame
  logo, with the cap at 85. Both guests run at the cap: 11 ms frames
  give 91 a second.
- 9.0.4 reaches the menu later. 20 s after Quake came to the front, 8.6
  showed the menu each time, while 9.0.4 still showed the id logo
  cinematic. The counts first taken then on 9.0.4 (335 and 338) were of
  the cinematic. The 454 comes from a later boot, counted at 45 s with
  the menu on screen, after which Quake was quit from its console. The
  reason is TCP/IP waiting for a network; see "Quake's later menu on
  9.0.4" below.
- Load: another agent's emulator ran at 45 to 115% CPU during some runs
  on each guest.

RAVE under Quake, through Apple's OpenGL instead of ours: 8.6 with
OpenGL 1.0 as installed, Apple's OpenGLLibrary in place, our RAVE
plug-in added, `opengl false`. One boot with `rave true` and one with
`rave false`.

- Quake stopped before its menu with the alert "Quake 3 Error: Could not
  initialize OpenGL" in both; OK quit it to the Finder. So Apple's
  OpenGL 1.0 does not start Quake here with or without our engine, and
  our engine is not what stops it. Why 1.0 fails was not looked for;
  9.0.4's Apple OpenGL was not tried.
- With `rave true`, `RAVE_LOG` shows something of Apple's querying our
  engine: gestalt selectors 0 and 1, and six device checks ("screen,
  depth usable"). No draw context was made. With `rave false` no log
  was written.
- At registration our engine answers selector 2 with 1 and selector 3
  with 5, which is what `OpenGLRendererATI` accepts ("Later: 3D
  acceleration for the guest" above). So the asker was probably that
  renderer, the part of Apple's OpenGL that imports RAVE, and it gave up
  after these calls. That is a guess; not followed further.
- So for Quake, RAVE applies only by way of Apple's OpenGL, and on 8.6
  that does not start; our OpenGL library draws Quake without RAVE.

Checks after the GLU change (2026-12-10): the emulator and library
from the GLU change, each run on a fresh disk copy with the new library
put in place of the old one.

| Test | Guest | Result | Earlier |
|---|---|---|---|
| Triangle program, the same copy as in the table above | 9.0.4 | 43,231 frames; edge (0, 64, 128), centre (86, 84, 85) | 45,776; same pixels |
| Same, the old emulator and library, same hour | 9.0.4 | 40,783 frames | |
| Quake demo001 timedemo | 9.0.4 | 26.7 s, 50.5 fps | 54.3 to 55.0 fps |
| Quake demo001 timedemo | 8.6, Apple's 1.0 with ours | 26.3 s, 51.1 fps | 53.3 to 54.4 fps |
| Quake menu frames in 5 s | 9.0.4; 8.6 | 454; 454 | 454; 455 |

- Pictures, demo and menu are unchanged.
- The lower counts probably come from load on the host. Other work ran
  on it, including up to two other agents' emulators at about 100% of a
  core each. With the triangle program, the old emulator and library,
  run in the same hour, did worse than the new ones.
- The timedemo was then run with old and new taken in turn, each on a
  fresh copy of the 9.0.4 disk, all within one hour:

  | Emulator | Library | fps |
  |---|---|---|
  | before the GLU change | before | 52.0, 52.3, 53.0, 53.6, 54.9 |
  | GLU change | GLU change | 51.1, 51.3, 51.4, 53.3 |
  | GLU change, with GLCall copied only for calls through the record | GLU change | 50.3, 51.8 |
  | the same | before | 52.1, 52.6, 54.3 |
  | before the GLU change | GLU change | 51.7, 52.6 |

  - All 16 runs are within 50 to 55 fps, while the host's load changed a
    lot from run to run. The load at each start did not follow the
    rate: one run with no other emulator going gave 52.0, one beside two
    others gave 54.9.
  - Taken by library, the eight runs with the new one average 51.7 fps,
    and the eight with the old one 53.1: about 1.4 fps (under 3%) less.
    Six of the eight new-library runs are below every old-library run.
    Taken by emulator there is no such split.
  - The emulator's only change on every call is a copy of the 144-byte
    GLCall. Copying it only for calls through the record changed
    nothing measurable, so that variant was not kept.
  - The library's per-call stub is the same as before. The new library
    has 3 KB more code and 4.6 KB more data (the record, its stubs and
    their TVECTs), so what loads after it lands at other addresses.
    Whether that costs Quake anything was not settled.
  - The triangle program showed no such difference.
  - The comparison was stopped there. The last run (52.6 in the fourth
    row) had `SS_JIT_STATS` on. Its pair with the new library was not
    run, so its JIT counts have nothing to be compared with.

Quake's later menu on 9.0.4 (2026-12-10). Each boot was timed from
launch. Once a second, testctl read the front application's name
(CurApName) and took a picture of the screen, and `ps` gave the
emulator's processor time.

| Run | Finder | Quake in front | First Quake picture | Menu |
|---|---|---|---|---|
| 8.6 | 10.6 s | 13.6 s | 13.6 s | 22.6 s |
| 9.0.4 | 10.6 s | 15.6 s | 29.8 s | 38.8 s |
| 9.0.4, `GL_LOG` | 11.6 s | 17.6 s | 31.7 s | 39.7 s |
| 9.0.4, `SS_JIT_STATS` | 11.6 s | 17.7 s | 30.7 s | 39.8 s |
| 9.0.4, `jit false` | 10.7 s | 16.7 s | 29.8 s | 38.8 s |
| 9.0.4, `ether slirp` | 10.6 s | 17.6 s | 17.6 s | 25.7 s |

- The difference is one wait. On 9.0.4 Quake is in front 13 to 14 s
  before it draws anything, and the screen still shows the desktop. On
  8.6 it draws at once. From first picture to menu takes 8 to 9 s on
  both.
- Our library was loaded for Quake when it came to the front. Its first
  call, aglGetVersion, came only at the end of the wait (`GL_LOG`), so
  the wait is before OpenGL starts.
- The wait does not depend on the processor. With the interpreter alone
  (`jit false`) it was as long as with the JIT. The emulator used about
  a whole core all through it (a little less only while `sample` ran).
- It is Quake's network start-up. Quake's console begins with
  `Sys_InitNetworking`: InitOpenTransport, then OTOpenEndpoint.
  - On 8.6, OTOpenEndpoint fails at once and Quake goes on. Why it
    fails there was not looked for. The difference may lie in each
    disk's TCP/IP set-up rather than in the system version.
  - On 9.0.4 it succeeds with "LocalAddress: 169.254.36.224", a
    self-assigned address. TCP/IP takes one when no DHCP server answers.
    The VMs have no `ether` line, so nothing answers.
  - With `ether slirp`, which has a DHCP server, the wait is gone and
    the menu comes at 25.7 s. The address Quake got there was not read,
    so that DHCP answered is inferred from the missing wait.
  - That TCP/IP is set to DHCP is read from the address, not from the
    control panel.
- What remains: 9.0.4 brings Quake to the front 2 to 4 s later than 8.6,
  counted from the Finder. Not looked into.
- Keys typed into Quake's console through testctl get lost when pressed
  less than about a second apart while `GL_LOG` slows the frames. Typed
  "quit" arrived as "q".

A JIT cost seen on the way (for the JIT work, not changed here). A
3-second `sample` was taken in the wait, with the JIT on.
- About 37% of the emulator thread's samples were in
  `ppc_jit_aarch64_compile` and `jit_compile_block`. A quarter of those
  (10% of all) were in `___chkstk_darwin`, called from
  `jit_compile_block`.
- `SS_JIT_STATS` printed no line in the wait. It prints only when a
  block is compiled, so nothing was compiled.
- So these were cache hits. Each return to the dispatcher
  (`ppc-cpu.cpp`, the JIT loop) calls `ppc_jit_aarch64_compile`. On a
  hit, that looks the block up, then calls `jit_compile_block`. That
  function looks the block up again, and its large stack frame costs a
  stack probe on every call.
- Answering a hit inside `ppc_jit_aarch64_compile` would skip both.
- How much that matters outside a wait loop like this one, which
  returns to the dispatcher often, was not measured.

OpenGL's copy into the guest window (2026-12-10). The JIT branch's
profile of the Quake III demo put `present` (aglSwapBuffers) at 19% of
the emulator thread: about half waiting for the GPU's picture, half
copying it into the guest's pixels.
- The copy went pixel by pixel. For each pixel it tested a mask of the
  visible and clip regions, built for every frame, and called a gamma
  function.
- Now (`opengl/gl_pixels.h`):
  - When both regions are rectangles, as for a window nothing covers,
    the rows inside them are copied whole. Other shapes still take a
    mask, copied in runs.
  - The ramp is folded into four (32 bits) or three (16 bits) tables of
    256 entries, one per channel, so that a pixel is the OR of its
    channels' entries. With no ramp at 32 bits a row is a byte swap.
- `tests/opengl/run.sh` checks it against the old copy, kept in the test,
  on random windows, regions, depths and ramps: 100,000 cases, no pixel
  different. Per 1024x768 frame on this Mac (one run):

  | Case | Before | Now |
  |---|---|---|
  | 32 bits, no ramp | 1.32 ms | 0.11 ms |
  | 32 bits, through a ramp (Quake) | 1.59 ms | 0.58 ms |
  | 16 bits, no ramp | 1.27 ms | 0.47 ms |
  | 16 bits, through a ramp | 1.87 ms | 0.52 ms |

- Quake III demo, demo001 timedemo on 9.0.4 at 1024x768, Millions,
  builds before and after run in turn. `sample` ran for 5 s. Samples
  are of the emulator thread. "Copy" is the old copy with its region
  mask, or `gl_pixels::put`. "Wait" is `SDL_WaitForGPUFences`.

  | Run | Sampled from | Build | fps | Thread | present | Copy | Wait |
  |---|---|---|---|---|---|---|---|
  | 1 | 8 s | before | 51.4 | 2881 | 271 (9.4%) | 150 | 85 |
  | 2 | 8 s | after | 54.3 | 2810 | 153 (5.4%) | 41 | 88 |
  | 3 | 8 s | before | 50.9 | 2867 | 254 (8.9%) | 151 | 81 |
  | 4 | 8 s | after | 53.9 | 2813 | 163 (5.8%) | 58 | 77 |
  | 5 | 14 s | before | 45.8 | 2649 | 332 (12.5%) | 179 | 114 |
  | 6 | 14 s | after | 49.4 | 2698 | 210 (7.8%) | 39 | 131 |
  | 7 | 14 s | before | 47.9 | 2714 | 396 (14.6%) | 208 | 142 |
  | 8 | 14 s | after | 47.3 | 2520 | 204 (8.1%) | 9 | 146 |

  - Runs 1 to 4 began sampling 8 s after Return was sent to start the
    timedemo, and the window overlapped the level loading: timing the
    calls themselves (below) gave present about 12% of the frame.
    Runs 5 to 8 began at 14 s, inside the demo, and agree with that.
  - Other emulators were running on the Mac throughout, three of them
    busy during runs 5 to 8, so the fps moves with load; the sample
    counts are the firmer measure.
  - In the demo proper present went from 12.5–14.6% of the thread to
    about 8%, nearly all of it the wait for the GPU.
  - The commit (0a7268a7) gave 9% to 5.6%, from runs 1 to 4. Runs 5 to 8
    replace those figures.
  - Compared with the JIT branch's 19%, the cost per frame is the same:
    - That 19% is 731 of 3,789 samples. It was taken on the `jit-perf`
      branch (its step 3, c5777a48), with `sample` over the whole demo
      run, at 62.7 f/s under sampling. That is about 3.1 ms of present
      in a 15.9 ms frame.
    - Runs 5 and 7 here, with this branch's JIT and the old copy, give
      2.7 and 3.1 ms of present per frame, in frames of 21 ms.
    - Present takes about the same time on each branch. The share differs
      because that branch's JIT makes the rest of the frame shorter. Per
      frame (share divided by fps), present is now about 1.6 to 1.7 ms.
  - Run 8's copy count (9 against 39 to 58) is unexplained: the gamma
    ramp was the same as in the other runs.
- The picture is the same. With `glgamma true` and `false`, testctl took
  shots of Quake's menu at 30, 34 and 38 s after launch, with each build.
  Rows 259 to 767, below the menu's animated part, match pixel for
  pixel between the builds.
  - With `glgamma true` the pixels go through Quake's ramp, the table
    path. With `false` they take the byte swap.
  - The two settings differ in every lit pixel of those rows (115,523),
    so the comparison would have shown a wrong ramp.
  - The pictures were looked at as well.

Swaps that do not wait for the picture (2026-12-10). After the copy,
nearly all of present was the wait for the GPU.
- Timing the calls themselves, with a build that logs each one (9.0.4,
  demo001 timedemo, as above):

  | | Present | Of which, the wait | GPU work per frame | Frame |
  |---|---|---|---|---|
  | Demo proper | about 2.2 ms | 1.26–1.39 ms | 12,500–16,500 vertices in 117–169 batches | 15.5–22 ms |
  | Menu, capped at 60 f/s | about 1.4 ms | about 0.65 ms | 6 vertices | 16.7 ms |

  - Present was about 12% of the frame, as in runs 5 to 8 above.
  - About 0.65 ms of the wait is there even for six vertices: it is the
    round trip, not the drawing.
  - After a swap Quake's next call (glDrawBuffer) comes at least 3.4 ms
    later, and usually 5.5 to 15 ms later.
- So aglSwapBuffers now sends the frame and its read-back to the GPU and
  returns (`rave_gpu::FinishLater`, which keeps the fence). The picture
  goes into the window later, by one of three routes:
  - at the program's next call into the library, waiting for the fence
    if the GPU is not done;
  - at a VBL (`GLVBL`, called from the SDL video driver's `VideoVBL`),
    for a program that makes no call;
  - before a gamma change, so that the picture goes through the ramp it
    would have had.
- What a program can see: until then its window's pixels hold the frame
  before. A program that reads them back between a swap and its next
  call gets that frame.
- A picture written after its swap has returned must not cover what was
  drawn into the window meanwhile. The first version (3250e36b) checked
  only that the window's port and regions were unchanged. Two faults were
  left:
  - a window closed between a swap and the next call got the picture
    through its freed port;
  - a menu or drag outline drawn over the window was covered at the next
    VBL.
- So every late write now also checks the window's pixels (25066390;
  replaced the same day by a merge per pixel, in the next section):
  - Each picture put into a window keeps every eighth row of it, a
    different eighth each time.
  - A swap returns early only if the last picture went to the same place
    and size and its kept rows are unchanged. The first swap into a
    window waits, and so does the first after the window moves or
    changes size.
  - When the picture is due, the window's port, regions, place and kept
    rows must be as they were. If not, a VBL or a gamma change leaves the
    picture for later, and the program's next call drops it.
  - If only the kept rows changed, something drew into the window between
    swaps. That context's swaps then wait from then on, and standard
    error says so once.
- A swap still waits when:
  - the video driver has not called `GLVBL`;
  - `GL_SWAP_WAIT=1` is set;
  - the window and the context differ in size;
  - a region of the window is not a rectangle;
  - it is the first into its window, or the first since the window
    changed;
  - its window has been drawn into between swaps.
- Limits:
  - A dropped picture is a lost frame. A program that draws into its
    window after a swap (the `--paint` test below) keeps, under its
    drawing, the frame before that swap's. With `GL_SWAP_WAIT=1` it
    would be that swap's own frame.
  - Drawing that misses the kept rows goes unseen: a change of fewer than
    eight rows is caught only if it covers a kept row, so the picture can
    cover it.
  - The guest draws its cursor into the screen's pixels. One pass of the
    pointer over a GL window makes that context's swaps wait for the rest
    of its life (the pointer test below). In the Quake runs, where
    nothing moved the pointer, no context switched. Letting a context
    return to early swaps after some unchanged frames would lift this;
    not done.
- `GL_LOG` counts swaps by route, drops and held VBLs every 100 frames
  and at unload.
- Tests:
  - gltest, on the host side, checks each route: the first swap waits;
    the next goes in at a call or at a VBL; a VBL leaves a picture whose
    window was drawn over, until the pixels are back; a moved window
    drops the picture and its next swap waits; a window drawn into makes
    the swaps wait.
  - In the guest, `mkgltest.py`'s programs, on 9.0.4 in a 1024x768
    window, Millions, with the gated build. Each draws for 20 s (Test,
    Overlay) or 4 s (Stop, Paint, Dispose); a shot was taken 6 s after
    it came to the front, and looked at.

    | Program | Swaps | Waited | At a call | At a VBL | Dropped | VBLs held | Shot |
    |---|---|---|---|---|---|---|---|
    | Test | 51,053 | 1 | 50,885 | 167 | 0 | 0 | the triangle on blue |
    | Overlay | 50,928 | 50,928 | 0 | 0 | 0 | 0 | the rectangle whole (3,200 of 3,200 pixels black) |
    | Still | 1 | 1 | 0 | 0 | 0 | 0 | the triangle |
    | Stop | 11,412 | 1 | 11,384 | 27 | 0 | 0 | red |
    | Paint | 11,172 | 1 | 11,142 | 28 | 1 | 480 | the rectangle whole, over the frame before the last |
    | Dispose | 8,821 | 1 | 8,788 | 31 | 1 | 480 | the desktop, nothing where the window was |
    | Test, pointer moved over it | 55,440 | 46,546 | 8,864 | 30 | 0 | 0 | the triangle |

    - Overlay's second swap found its rectangle in the kept rows and
      waited, as did every swap after it. Standard error said so once,
      as it did for Paint and for the pointer.
    - Paint's last picture was held for its 8 s (480 VBLs) and dropped at
      its next call. So was Dispose's, whose window was closed: its shot
      was taken 2 s after the close.
    - The pointer was moved over the window and away 3 s in. Its swaps
      waited from then on, and no picture was dropped.
    - Two of the pointer test's three shots are torn: at one row, both
      edges of the triangle step sideways by about 5 pixels, so the rows
      above hold one frame and those below another. The same test with
      waiting swaps (0a7268a7) gave three whole shots. What was checked:
      - testctl's `shot` (`capture_screen`) reads the guest's pixels from
        its own thread, with no lock, so it can catch a copy half done
        in either build;
      - the triangle turns 3° a frame, about 5 pixels at its corners, and
        the test drew 2,200 frames a second with waiting swaps and 2,800
        with the gated build;
      - `GLVBL` runs on the emulator thread (the guest's VBL task calls
        `VideoVBL` as a native op), so two copies never overlap.
      The tears are taken to be the shot's, not the window's. Whether
      the gated build tears shots more often was not tested further.
  - The test VMs boot 9.0.4 with `rave true` and `opengl true`, so each
    of these runs rechecked that boot. `tools/rave/gputest`, for the
    change to `rave_gpu`, passed.

- Quake III demo, demo001 timedemo on 9.0.4 at 1024x768, Millions. The
  build whose swaps wait (the copy alone, 0a7268a7) and the gated build
  (25066390) ran in turn. `sample` ran for 5 s from 14 s after Return.
  Samples are of the emulator thread. The share counts present and the
  delivery of its picture at a later call or VBL (`deliver`). "Copy" is
  `gl_pixels::put`, "Wait" `SDL_WaitForGPUFences`, both below those
  functions.

  | Run | Swaps | fps | Thread | Present and delivery | Copy | Wait | Kept rows |
  |---|---|---|---|---|---|---|---|
  | 1 | wait | 49.7 | 2447 | 167 (6.8%) | 48 | 85 | – |
  | 2 | gated | 54.6 | 2614 | 145 (5.5%) | 65 | 12 | 11 |
  | 3 | wait | 52.8 | 2724 | 233 (8.6%) | 23 | 168 | – |
  | 4 | gated | 57.5 | 2738 | 156 (5.7%) | 77 | 10 | 8 |
  | 5 | wait | 52.7 | 2188 | 177 (8.1%) | 44 | 89 | – |
  | 6 | gated | 54.7 | 2353 | 137 (5.8%) | 72 | 7 | 23 |

  - Per frame (share divided by fps), present and delivery went from
    1.37–1.63 ms to 0.99–1.06 ms.
  - Each gated run was 2.0 to 4.9 fps faster than the run before it.
    Other emulators were busy on the Mac throughout, so the fps moves
    with load.
  - The wait went from 85–168 samples to 7–12. Keeping and comparing
    rows took 8–23.
  - The copy took more samples in the gated runs (65–77 against 23–48),
    as it did with the first version (71–79). Not explained.
  - No gated run's context switched to waiting swaps.
  - The first version (3250e36b), in two runs on the same day, gave 55.2
    and 56.6 fps against 50.7 and 54.7 with waiting swaps, and 5.0–5.1%
    against 7.8–9.6%. The gating costs about half a percent of the
    thread, mostly the kept rows.
- The picture is the same. As for the copy, shots of Quake's menu at
  30, 34 and 38 s, one run of each build with `glgamma true` and one
  with `false`: rows 259 to 767 match pixel for pixel between the builds,
  in all twelve shots. They were looked at as well. The two settings
  still differ in all 115,523 lit pixels of those rows. In the gated
  build's runs, the context's swaps never switched to waiting, and no
  picture was dropped or held:

  | `glgamma` | Swaps | Waited | At a call | At a VBL |
  |---|---|---|---|---|
  | true | 4,592 | 1 | 2,303 | 2,288 |
  | false | 4,552 | 1 | 2,165 | 2,386 |

  - About half went in at a VBL, at the same rate all through the run
    (the log's count every 100 swaps). Quake's next call after a swap
    comes 3.4 to 15 ms later (above), so a VBL often comes first.
  - Without `sample`, these four runs' timedemos gave 55.0 (`true`) and
    57.2 (`false`) fps with waiting swaps, and 62.0 and 62.2 with the
    gated build.
- Two ideas were not taken:
  - Sending each batch to the GPU as it comes, so that less is left at
    the swap. The 0.65 ms round trip stays, so at most half the wait
    goes.
  - Showing the GL surface on the host directly, in seamless and window
    modes, without the read-back. The guest's pixels would then not hold
    the picture, and the window, region and overlay checks would have to
    move into the video drivers. Not done.

#### The late picture merged per pixel (2026-12-10)

The kept rows above changed the picture in two ways: Paint's last frame
was dropped, so the rectangle sat over the frame before it, and drawing
of fewer than eight rows could be missed and covered. They were replaced
(04ec65ad, fdf710c5):
- At an early swap, the swap copies the window's pixels where the
  picture goes (a 1024x768 window: 3 MB, about 0.05 ms).
- When the picture is due, at a call, a VBL or a gamma change, it goes
  only into pixels that still equal that copy. A pixel the guest changed
  in between was drawn after the swap and stays, as it would have with a
  waiting swap. `gl_pixels::merge` compares row by row, and pixel by
  pixel only in rows that changed. tests/opengl checks it against a
  pixel-by-pixel merge, at 16 and 32 bits, with and without a ramp.
- Nothing is held at a VBL any more. A picture is dropped only if the
  window moved, went, or changed its regions, on any route.
- The first swap into a window no longer waits.

Merging alone is not enough. A program that draws over its window after
every swap (Overlay, text over a game) draws, from its second frame on,
the values the copy already holds: the rectangle drawn after swap 2
equals the rectangle from frame 1 in the copy, so the picture covers it.
Frame 3's copy then has no rectangle, and frame 3 keeps it: the drawing
shows on every other frame. gltest shows this when the switch below is
taken out (frames 2, 4 and 6 lose the drawing). So:
- a picture that had to leave any pixel to the guest makes its context's
  swaps wait, and each waiting swap copies the window after its picture
  goes in;
- a waiting swap that finds the window as the last picture left it
  counts as calm; after 30 calm swaps in a row, over at least 30 VBLs
  (half a second), swaps return early again. The test programs draw
  about 2,800 frames a second, so swaps alone would allow that within
  one VBL.

What merging still gets wrong:
- A pixel drawn between the swap and its picture in the colour it
  already had looks untouched, and gets the picture. With a waiting swap
  it would keep that colour over the new frame. This shows only where
  the frame before had the drawing's colour and the new frame does not:
  black text drawn over a part of the frame that was black and is not
  any more, say. A program that draws the same thing after every swap is
  caught by the switch above as soon as its drawing first changes a
  pixel.
- Drawing that reads the window between the swap and its picture reads
  the frame before: an XOR drag outline, the cursor's saved background,
  CopyBits from the window. That frame's pixels are then drawn back where
  the cursor or outline was, and stay until the next picture.
- A window moved, closed or covered between the swap and its picture
  loses that picture.

Tests:
- tests/opengl: 20,000 random merges, at 16 and 32 bits, with drawing
  that sometimes rewrites a pixel's own value, give the same pixels and
  the same count of kept pixels as a plain pixel-by-pixel merge. At
  1024x768 and 32 bits, the copy at the swap takes 0.05 ms a frame and
  the merge 0.23 ms.
- gltest: 94 checks pass (98 with the counter below), covering:
  - a picture going in at a call or a VBL;
  - drawing over the window that stays, with the picture around it;
  - six frames of an overlay drawn after every swap;
  - the 30th calm swap still waiting and the 31st returning first;
  - a move dropping the picture at a call and at a VBL;
  - a gamma change.

  With the switch to waiting taken out, 5 checks fail: the overlay on
  frames 2, 4 and 6.
- In the guest: `mkgltest.py`'s programs on 9.0.4, in a 1024x768 window
  at Millions, with the final build (fdf710c5). Shots were taken 3 s
  after each program came to the front (while drawing) and 6 s after
  (idle, for Stop, Paint and Dispose). They were compared pixel by pixel
  with the same programs under `GL_SWAP_WAIT=1`, and looked at. The
  triangle turns 3° a frame, so shots taken while drawing differ in its
  angle from run to run.

  | Program | Swaps | Waited | At a call | At a VBL | Dropped | Left to the guest | Idle shot |
  |---|---|---|---|---|---|---|---|
  | Test | 44,585 | 0 | 44,386 | 199 | 0 | – | – |
  | Overlay | 47,057 | 47,056 | 1 | 0 | 0 | 3,200 pixels, once | – |
  | Still | 1 | 0 | 0 | 1 | 0 | – | the same as with `GL_SWAP_WAIT=1` |
  | Stop | 9,786 | 0 | 9,745 | 41 | 0 | – | the window the same (red) |
  | Paint, 4 runs | 7,862–10,534 | 0 | all but 35–51 | 35–51 | 0 | 3,200 pixels in 2 runs | the rectangle whole, over a whole frame, in all 4 |
  | Dispose, 4 runs | 10,112–10,645 | 0 | the rest | 23–41 | 1, in 3 runs | – | the same as with `GL_SWAP_WAIT=1` in all 4 |
  | Once, 2 runs | 52,031–52,319 | 1,274–1,318 | the rest | 177–195 | 0 | 3,200 pixels, once | – |
  | Test, pointer moved over it 60 times | 45,040 | 0 | 44,847 | 193 | 0 | – | – |

  - Outside the window, the idle shots differ only in the menu bar's
    clock and where the guest's cursor is.
  - Paint and Dispose: each program stops drawing at the first frame
    whose `TickCount` reaches its end. The tick moves at the VBL that
    also puts pictures in. When that VBL comes between the last swap and
    `TickCount`, the last picture is already in before the program paints
    or closes its window. Otherwise it is due at the next VBL, after the
    paint or the close. In the second case Paint's merge leaves the
    rectangle to the guest (2 of the 4 runs), and Dispose's picture is
    dropped (3 of 4), with nothing written through the closed window's
    port.
  - Once (`--once`) paints the rectangle once, 3 s in, and draws on. Its
    first picture after the paint left the rectangle to the guest, its
    swaps went back to waiting, and after 30 calm swaps and 30 VBLs
    (about 1,300 swaps at its rate) they stopped waiting again. Under
    `GL_SWAP_WAIT=1` all 55,255 swaps waited. In both builds the frames
    after the paint cover the rectangle, as the program draws over the
    whole window.
  - Overlay: its first early swap's picture left the rectangle to the
    guest, and every swap after it waited, as under `GL_SWAP_WAIT=1`.
    Its 6 s shot is torn: rows 90 to 124 hold a frame without the
    rectangle and rows 125 to 129 the rectangle, and the triangle's edge
    steps. That is testctl's unlocked shot meeting a put halfway.
  - The pointer no longer makes swaps wait. Only drawing between a swap
    and its picture counts now. The guest draws its cursor at a VBL, and
    over 60 moves it never fell between a swap and its picture: so
    `GLVBL` seems to come before the cursor in a VBL (not checked in the
    guest's code). What the cursor draws over the window between frames
    is covered by the next picture, as with a waiting swap. The gated
    build waited from the pointer's first pass on (46,546 of 55,440
    swaps). Here neither the run above nor one with two moves (on
    04ec65ad) waited for any swap. Of their six shots, one, taken before
    the pointer moved, is torn at one row.
  - Quake's menu, as for the copy: shots at 30, 34 and 38 s. With
    `glgamma true`, rows 259 to 767 match pixel for pixel between this
    build and the build whose swaps wait (0a7268a7). With `glgamma
    false`, this build's shots differ from its `true` shots in all
    115,523 lit pixels of those rows. The `false` run of the waiting
    build was not taken (the timing lock). In the menu no swap waited and
    none was dropped. About half the pictures (2,261 to 2,314 of about
    4,580) went in at a VBL, the rest at a call.
  - Rechecked with the counter (da7db5d3), one run each, two of Paint and
    Dispose: the same results. Still, Stop and both Dispose idle shots
    match `GL_SWAP_WAIT=1` pixel for pixel (one Dispose picture dropped).
    Both Paint runs left the rectangle to the guest, and their shots show
    it whole over a whole last frame. Overlay kept it whole and waited
    from the first merge on. Test's 51,597 swaps did not wait and lost
    no picture. Once waited 1,249 times, then went back to early swaps.
  - Seamless mode (2026-12-11, `--screen seamless`, guest screen
    3440x1430), one run each:
    - Paint's late picture left the rectangle to the guest, as in window
      mode, and the idle shot holds it whole over a whole frame, as with
      `GL_SWAP_WAIT=1`.
    - Test's 36,711 swaps did not wait, and none lost its picture.

    The shots are of the guest's pixels. The host windows' own pixels
    were not captured, and Quake was not run in seamless mode.

Quake timing, **taken under load**: at 22:30 the Mac's load average was
63 (about 56 at these runs), with two or three other emulators busy at
the start of each run. The fps and shares below are not for conclusions.
The rerun under the shared timing lock, against main, follows this
table.

| Run | Build | fps | Thread | Present and delivery | Put | Merge | Take | Compare | GPU wait |
|---|---|---|---|---|---|---|---|---|---|
| 1 | waiting (0a7268a7) | 46.0 | 2,621 | 208 (7.9%) | 59 | – | – | – | 99 |
| 2 | gated (25066390) | 51.7 | 2,781 | 159 (5.7%) | 85 | – | – | 7 | 9 |
| 3 | merge (fdf710c5) | 52.4 | 2,729 | 165 (6.0%) | – | 100 | 18 | 11 | 10 |
| 4 | merge | 52.1 | 2,741 | 185 (6.7%) | – | 113 | 9 | 21 | 15 |
| 5 | waiting | 48.6 | 2,804 | 200 (7.1%) | 40 | – | – | – | 121 |
| 6 | gated | 44.5 | 2,647 | 164 (6.2%) | 91 | – | – | 12 | 8 |
| 7 | gated | 46.9 | 2,680 | 127 (4.7%) | 63 | – | – | 10 | 8 |

- The sample counts are firmer than the fps. The merge (100 to 113
  samples) costs more than the plain put (40 to 91), as it also reads
  the copy and the window for each pixel. With the copy taken at the
  swap and the compares, it comes to 129 to 143 samples, against 75 to
  103 for the gated build's put and row compare. The GPU wait stays at
  the gated build's level, against 99 to 121 when swaps wait.
- No run's swaps went to waiting.

Quake timing under the shared timing lock (2026-12-11, 03:49 to 04:05).
Three arms ran in turn:

- main (fabd8e3f) with main's library;
- this build (da7db5d3);
- this build with `GL_SWAP_WAIT=1`.

Each run is the demo001 timedemo, with the emulator thread sampled for 5 s.

The load was not ours. Spotlight and a web page held the 1-minute load
at 4.5 to 6 throughout, and it never reached 3. Under the rule agreed at
03:15:

- each run started once the lock had been held for 10 minutes;
- a run above 4 at either end counts as under load, provisional, so
  all of these do;
- a run above 8 at either end was repeated at most twice, and the last
  try kept. merge 3 was repeated twice and is kept at 62.5 fps, with
  8.82 at the end.

The third wait run did not start: the slot's 25 minutes ran out.

| Run | Build | fps | Load before / at the end | Thread | Present and delivery | Put | Merge | Take | Compare | GPU wait |
|---|---|---|---|---|---|---|---|---|---|---|
| main 1 | main | 57.4 | 4.57 / 5.67 | 2,176 | 32 (1.5%) | – | – | – | – | 7 |
| merge 1 | merge | 64.0 | 5.46 / 5.22 | 2,133 | 11 (0.5%) | – | 10 | 1 | 1 | 0 |
| wait 1 | merge, waiting | 60.7 | 5.12 / 5.99 | 2,184 | 14 (0.6%) | 7 | – | – | – | 6 |
| main 2 | main | 57.3 | 5.99 / 6.10 | 2,256 | 34 (1.5%) | – | – | – | – | 6 |
| merge 2 | merge | 63.8 | 6.09 / 5.75 | 2,210 | 27 (1.2%) | – | 17 | 3 | 3 | 2 |
| wait 2 | merge, waiting | 60.3 | 5.85 / 4.54 | 2,236 | 21 (0.9%) | 8 | – | – | – | 8 |
| main 3 | main | 57.0 | 4.58 / 5.03 | 2,233 | 44 (2.0%) | – | – | – | – | 10 |
| merge 3, try 1 | merge | 64.2 | 5.59 / 8.71 | 2,208 | 15 (0.7%) | – | 9 | 1 | 1 | 1 |
| merge 3, try 2 | merge | 62.4 | 8.41 / 6.17 | 2,225 | 31 (1.4%) | – | 22 | 4 | 2 | 2 |
| merge 3, kept | merge | 62.5 | 6.08 / 8.82 | 2,220 | 38 (1.7%) | – | 22 | 3 | 7 | 3 |

Per alternating pair, the ratio of fps:

| Pair | merge / main | merge / waiting |
|---|---|---|
| 1 | 1.115 | 1.054 |
| 2 | 1.113 | 1.058 |
| 3 | 1.096 | – |

- Each arm's fps spread is small beside the gaps between arms:
  - main: 57.0 to 57.4;
  - this build with swaps waiting: 60.3 to 60.7;
  - the merge: 62.4 to 64.2.

  Provisionally, the merge is about 11% faster than main (10% in pair 3,
  where the kept run ended at a load of 8.8), and 5 to 6% faster than its
  own waiting swaps.
- This build with waiting swaps is itself about 5% faster than main.
  A guess, not measured apart: that 5% is the faster copy into the
  window, as main's present() takes 32 to 44 samples against 14 to 21.
  The rest of the merge's gain is not waiting at the swap.
- The swap's share of the thread here is 0.5 to 2%. Last night's runs
  under a load of 56 gave 4.7 to 7.9%. A guess: that thread was being
  preempted, which inflated the samples of the copy and the merge.
- The merge's samples (9 to 22) are still above the waiting swap's put
  (7 to 8), as last night.

For branch `frame-present`: `GLPicturesWritten()` (in `opengl.h`) counts
the pictures written into the guest: each at a swap that waits, and each
merge of a late picture. A delivery that drops its picture is not
counted. Any thread may read it. That branch's `QuietCompare` can check it
as it checks `host_input_count`, so that the first picture after a quiet
spell is not up to 67 ms late. gltest checks the count at a waiting swap,
at a call and at a VBL (98 checks).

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
