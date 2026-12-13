# Plan: SheepRazor

The full log up to this rewrite, with every measurement and session note,
is in git history: `git show 527f7d1e:PLAN.md`.

Dated entries here are kept to a few lines. Measurements and run-by-run
detail go in pull request bodies and commit messages.

Goal: a SheepShaver fork in which classic Mac OS windows appear on the host
desktop as host windows, with no emulator frame and no guest desktop, as
the Classic environment did in early Mac OS X. Guest windows keep the
decorations the guest draws, and their functions (close, zoom, collapse,
drag, grow) map to the host's. It works on every host SheepShaver runs on.
The owner's other requirements are under "Decisions".

## Architecture

### The hard constraint

Classic Mac OS has no per-window backing store. Applications draw only the
visible parts of their windows into one shared frame buffer, and covered
pixels exist nowhere. The guest decides where a click lands from its own
geometry. So:

- A guest window's host position equals its guest position, and each guest
  display is the size of a host display (see "Display changes").
- Guest stacking follows host stacking: a raise on the host is forwarded to
  the guest.
- A single guest window cannot be moved coherently to another virtual
  desktop, because the guest still treats it as on screen.

### Where window geometry comes from

The host reads the Window Manager's layer tree straight from guest memory
at each tick (`seamless.cpp`), with no guest code. This was chosen over
trap patches and a guest agent after the phase 1 spike (2026-12-07).
`tools/guestwin/guestwin.py` reads the same tree; its fixture is
`tools/guestwin/fixtures/os904-finder-stickies.json`. Verified on 9.0.4
only:

- Low memory `0x0A90` points at a layer: the one holding all application
  layers, or the current application's own. Parent pointers lead to the
  root.
- The tree: the root; the layer of system and floating windows (Control
  Strip); then a layer holding one layer per application, front application
  first. Children run front to back.
- Record offsets: `+0x4A` int16 `0xDEAD` marks a layer; `+0x6C` windowKind
  (8 for layers and for some windows alike); `+0x6E` visible; `+0x6F`
  hilited; `+0x72` structure region; `+0x76` content region; `+0x82` parent
  (layers); `+0x86` title handle (windows); `+0x90` next sibling; `+0x94`
  first child (layers).
- Regions include the drop shadow. A layer's structure region is the union
  of its visible children.
- A hidden application clears its layer's visible flag and empties its
  windows' regions; the windows' own flags stay set, so test the layer's.
- Menus are not windows. The handle at `0xB5C` lists the open menus: its
  first word is the innermost one's offset (0 when none), and entries are
  28 bytes from offset 28, each starting with the menu's rectangle.
- Unusable: `WindowList` (`0x9D6`) follows the running process, and
  `CurApName` (`0x910`) names the running process, not the front one.
- `MBarHeight` (`0x0BAA`) is swapped per process, so a read at the tick gets
  whichever process is current.

### Backing store

**Layer 1 (built): pixels the host keeps.** Each host window has a buffer
of its guest window's size. Visible parts are copied in from the frame
buffer; covered parts keep the last pixels seen there. With position and
stacking in step, a covered part is covered on the host too, so stale
pixels show only where the host shows a window on its own (Mission
Control, thumbnails, minimise animations). It needs no guest code.

**Layer 2 (research, M3): a guest extension, working name "Seamless
Enabler".** It gives each window an offscreen port, makes the Window
Manager treat every window as unobscured, and talks to the host through a
`NATIVE_SEAMLESS_*` thunk. An application that draws straight to the screen
drops back to layer 1, remembered per application. Layer 1 stays
underneath in any case.

### What the overlay shows

One transparent, borderless window per display. In `screen seamless`
(per-window mode) it carries the guest menu bar while the emulator is
active, open menus, drag outlines, and changed pixels while the button is
down or a menu is open (so pop-ups nobody announces, such as Control Strip
menus, show). The desktop port's visible region stays transparent, which
hides the desktop pattern and icons. In `screen seamless/overlay` (M1)
everything but the desktop shows in the overlay. The idea is from zydeco's
rootless mode for Basilisk II (README, "Origin").

**Menu bar.** On macOS the guest menu bar covers the host's, as Classic's
did. The guest screen starts below the top of the display by the
difference in menu-bar heights, so both end on the same row. The rows
above are black, and a click there goes to the guest menu bar. On Windows
the guest screen fills the work area.

**Desktop mode** (Ctrl-F2; testctl `desktop on|off`) shows the whole guest
screen in a full-screen Space on macOS. Host windows made meanwhile are
held back (`HostWin::held`). For 90 ticks after it ends a change in host
order is not taken for a raise. Leaving the Space is asked again every 3 s
until done. On a display with a camera housing the Space starts below it.
Seamless mode keeps the guest screen at the display's full height; in the
Space, desktop mode the user turned on switches the guest to the Space's
size through the display-follow path, and back on leaving
(`seamless::LayoutFollows`, `seamless::SpaceLayout`). Program mode, and
desktop mode for a program that has the screen, keep the guest's size,
shown scaled. What the overlay shows, its shape and the pointer go by the
rows above the guest screen that fit the window as it is
(`seamless_rows`), and the pointer goes through SDL's scaling and bands
(`seamless::OverlayToGuest`).

**`autodesktop`** (default true, `seamless::AutoDesktop`, constants in
`seamless.h`) enters desktop mode after the guest menu bar has been hidden
(`MBarHeight` 0, no menu open) for 30 ticks, and leaves after it has been
back for 90, only if it was the one that entered. Runs of 6 ticks or less
are ignored, because `MBarHeight` is per process.

### Host architecture

- `SheepRazor/src/seamless/`: the platform-neutral core (tree reading,
  region decoding, masks, `AutoDesktop`), with unit tests in
  `tests/seamless/run.sh`. `seamless_host.cpp` is the SDL3 host side.
  `MacOSX/utils_macosx.mm` and `Windows/seamless_windows.cpp` are the
  platform shims. Guest state is captured on the emulation thread and
  handed on as a snapshot.
- Everything sits behind `ENABLE_SEAMLESS` and `screen seamless`, in new
  files where possible, to keep upstream merges cheap.
- The source folder was renamed from `SheepShaver/` to `SheepRazor/`
  (74d93b12). Upstream merges need `merge.directoryRenames=true`, and
  patches for upstream must be made on its layout. The Xcode project,
  scheme and entitlements keep their old names.

**Host windows.** One borderless SDL window per guest window, titled with
its guest title (MacRoman to UTF-8) and clipped to its display.

- Every window has an SDL shape (`HostShape()`). SDL sets mouse
  pass-through from the shape on each mouse move, and clears it on a window
  without one. On macOS the shape decides hit-testing only and the pixels'
  alpha decides what shows; on Windows the shape is the window region and
  decides both.
- `SeamlessPool` wraps each tick's seamless work in a release pool on
  macOS. Without it, closed host windows stayed alive.
- Host order is read (`seamless_window_ranks`) every 6 ticks, and every 60
  after 10 s with no input, activation change or restack.
- A host raise is forwarded only within 60 ticks of the emulator's
  activation; while it is active, the guest orders the windows. If the
  guest refuses a raise (a modal dialog is up), the host window is put
  back.

**Calls into the guest.**

- A routine chained into `jGNEFilter` (`0x29A`) is one emulator opcode,
  `OP_SEAMLESS_GNE`. There, inside the application fetching an event and
  with the filter's registers, the host calls `GetCurrentProcess`,
  `SetFrontProcess`, `SelectWindow` and Display Manager routines.
- `OP_SEAMLESS_WNE`, ahead of `WaitNextEvent` (`A860`), limits the front
  application's sleep to 3 ticks, or 1 while the pointer has moved in the
  last 15. Programs that draw their own pointer on null events (Kid Pix)
  need it. Window mode installs this routine alone, with the same wait,
  and there it only cuts the sleep to 1 tick while the pointer moves.
- SysError (`A9C9`) is patched too, and its calls go to `SEAMLESS_LOG`.
- The hooks go in once windows have been up for 600 ticks, or at the latest
  7,200 ticks after the tree became readable. Installed during extension
  loading, they crashed about one boot in six.

**Mouse grab.** Only when a program replaces the system's ADB mouse
handler (InputSprocket). The grab covers all our windows; Ctrl-F5 lets go.

### Display changes

Guest displays mirror the host displays, in number and size.

- `displays N` (1–4). Without it, macOS gives one guest display per host
  display at start-up, counted in `VideoInit` before the guest builds its
  name registry.
- All guest displays lie on one canvas. Each extra display has its own
  overlay, frame buffer and depth (six depths, with colour tables).
- The frame buffers sit in a reserved area (`video.cpp`): 80 MB for the
  first display and 48 MB for each of three more. The JIT's inline accesses
  and `sheepshaver_jit_access_valid()` accept that area.
- On a host display change, `seamless_read_layout` reads the layout; a
  second interrupt service tells the guest its display changed, and
  `VideoDisplaySize()` offers the new size through two custom mode IDs used
  in turn. `seamless_follow_display` moves the guest screen to the display
  it is on.
- From the event filter, `seamless_update_displays` places, enables and
  disables guest displays through the Display Manager, then calls
  `DMSaveScreenPrefs` so the arrangement survives a restart.
- The guest's display nodes are made at start-up, so their number is
  fixed until the guest restarts.
- `patch_finder_row_bytes` (`video.cpp`): Finder 9.0.4 keeps 13 bits of row
  bytes (`clrlwi r27,r4,19`), so on rows over 8191 bytes its drag highlight
  stayed on screen. The patch makes it 14 bits, and only runs while such a
  display exists.

### Frame presentation

- The redraw thread compares the guest frame with a copy of what was last
  sent: whole lines first, then 64-pixel boxes in each 64-line band between
  the first and last changed lines. It runs every `frameskip` refreshes
  (default 1: 60 a second in window mode, 120 in seamless mode on a display
  of 100 Hz or more).
- `QuietCompare` (`video_sdl3.cpp`): after 10 s with no change, no host
  event and no OpenGL or RAVE picture, the compare runs 15 times a second.
  Any of those brings back the full rate.
- OpenGL and RAVE wrap writes into the frame in `VideoFrameWriteBegin()`
  and `VideoFrameWriteEnd()`, OpenGL's late pictures from `GLVBL()`
  included. A compare that meets a write waits a tick.
- Upload and present run on the emulation thread, from `VideoVBL`. On macOS
  the texture is two IOSurface pixel buffers written in turn
  (`SS_FRAME_TEXTURE`). Other hosts use `SDL_LockTexture`. On macOS its
  fresh memory at each lock cost a page fault per page, most of a
  present's time.
- In seamless mode the redraw thread wakes the emulation thread to present
  only when something changed or host events came in.
- Why: an idle seamless VM went from about 25% of a core to 5–7%.
  `frameskip 1` costs the Quake III demo about 2 fps against 8, because
  presents run on the emulation thread (fix 3, under Planned).
- While the mouse button is held, seamless mode also shows what the guest
  draws outside its windows (drag outlines). That mask is brought up to
  date only inside the rectangles the redraw thread found changed
  (`seamless::MaskRect`), not by a compare of the whole frame at every
  VBL, which took 14 to 40% of the emulation thread during a drag.
  `SEAMLESS_DEBUG=dragcheck` checks it against the whole frame. With more
  than one display the rectangles are those written into the canvas.
- In seamless mode the copy into the texture applies the mask in the same
  pass, with no branch in it.
- Apple's Accelerate (vImage) was measured against these loops on
  2026-12-12 and not adopted: on one thread it is no faster than a plain
  loop the compiler makes vector code of, and its larger gains come from
  using more cores.
- `SS_FRAME_STATS=1` reports each step (AGENTS.md).

### Host platforms

| Host | State |
|---|---|
| macOS arm64 | Main platform: seamless mode, RAVE, OpenGL and the JIT. |
| macOS x86_64 | The 0.2.0 app is universal (arm64 and x86_64). The x86_64 slice, with SDL3 linked in, passed the instruction tests under Rosetta 2 only (the JIT legs differ on 8 `lfs` rows: Open faults); no Intel Mac has run it. |
| Windows (MinGW, 32-bit x86) | `SheepRazor.exe` with seamless mode (#6), built under MSYS2 or cross-built from macOS. |
| Windows (MinGW, x86-64) | Cross-built from macOS. The dyngen JIT runs (#27): templates made at build time, code cache within 1 GB of the executable (ASLR kept) and W^X. Everything is compiled but FP arithmetic, which stays on the interpreter (Open faults). On Windows 11 9.0.4 reached the Finder 3 of 3 times, with and without the JIT, at #27's head; the 0.2.0 zip is the same source after the other merges, cross-built and not run there. |
| Linux on X11 | x86-64: expected to work through SDL3; built only for the instruction tests (#25). AArch64 (#5): a Raspberry Pi 5 runs 9.0.4 with and without the JIT, on X11, Wayland and with no display, with sound, slirp, and RAVE and OpenGL through Vulkan; no physical display or seamless mode yet. |
| Linux on Wayland | Applications may not place their own windows, so XWayland is needed. |
| Haiku x86-64 | Not ported (M5). |

**v0.2.0** (branch release-0.2.0, a draft pre-release): #11, #12, #17, #19,
#26, #27, #28, #29, #30 and #31 merged, NewWorld (#7) and win64-avx2-exp
left out. A universal macOS app, a Windows x64 zip. The arm64 JIT's FPSCR
status-bit work (#28) is correct but about 5% slower on SRBench (12% on its
Mandelbrot part) until its planned fix.

**v0.2.1** (branch release-0.2.1): v0.2.0's source (the 0.2.0 draft was
never published) and the arm64 JIT saving the vector FP flags once a block
instead of at each operation, which gives back most of that speed. A
universal macOS app and a Windows x64 zip, as in 0.2.0.

**v0.2.2** (branch release-0.2.2): v0.2.1 and the desktop-scale-fix branch
(desktop mode below a camera housing, and clicks in scaled full-screen
modes). One pre-release carries the macOS universal zip, the Windows x64
zip and, for the first time, a Linux arm64 tarball (built on a Raspberry Pi
5 at the tag commit).

**The signed macOS build** (v0.1.0): Developer ID, hardened runtime,
notarized, with `allow-jit` for the JIT's `MAP_JIT`. SDL3 is built from
source for macOS 12 and bundled, since Homebrew's needs macOS 27 and the
hardened runtime refuses a library signed by someone else.

**Windows, what has run.** 2026-12-08: RAVE drew through Direct3D 12 and
Vulkan. 2026-12-10: 9.0.4 booted in window and seamless mode on Windows 11.
A 64-bit build passes the instruction tests on its interpreter and its JIT,
and booted 9.0.4 to the Finder (see the host table).

**Windows notes.**

- `seamless_windows.cpp` is the Win32 counterpart of the Cocoa helpers in
  `utils_macosx.mm`. The shape becomes the window region; SDL gives an
  all-clear shape no region at all, so `seamless_window_region` sets it
  again after SDL has.
- The overlay is topmost while the emulator is the foreground process and
  hidden otherwise. The guest screen fills the work area. Host order comes
  from the z-order.
- Expected differences from macOS, not all seen yet: a click in a
  background host window brings it forward at once, where macOS waits for
  the guest (the fix needs `WM_MOUSEACTIVATE` answered with
  `MA_NOACTIVATE`, which SDL does not expose); each guest window has a
  taskbar button; with a guest menu open, a click outside the guest's
  windows goes to whatever is beneath; desktop mode is macOS only.
- Seamless mode ignores `sdlrender software`, which cannot draw into
  transparent windows. The emulation runs on the main thread, where the
  windows are made and their messages pumped.
- The build rules (dyngen offsets, symbolic links) are in AGENTS.md,
  "Windows".

### Hook points

- Frame and input: `BasiliskII/src/SDL/video_sdl3.cpp`, shared with
  SheepShaver; the mouse goes in through `ADBMouseMoved`, `ADBMouseDown`.
- The platform video contract: `VideoInit`, `VideoExit`, `VideoVBL`,
  `VideoInstallAccel`, `video_mode_change`, `video_set_palette`,
  `video_set_gamma`, `video_set_cursor` and a few more.
- The tick: `OP_IRQ` (`emul_op.cpp`) runs `NATIVE_VIDEO_VBL` 60 times a
  second.
- Calling the guest: `Execute68kTrap`, `Execute68k`, `CallMacOS*` with
  `FindLibSymbol`. Patching it: `rsrc_patches.cpp`,
  `PatchNativeResourceManager`, the `NATIVE_*` thunks in `thunks.h`.

### RAVE, OpenGL and the JIT

**RAVE** (`rave.cpp`, `rave_gpu.cpp`). The guest plug-in, from
`tools/rave/mkplugin.py`, only jumps into the emulator: `NATIVE_RAVE`, with
the method number in r12. One engine is registered, as vendor 1 (ATI),
engine 5: Graphing Calculator uses only an ATI engine, and only if there is
exactly one. It draws through SDL's GPU API (Metal, Vulkan, Direct3D 12),
with shaders compiled from HLSL into `rave_shaders.h` by
`tools/rave/mkshaders.py`, and a CPU rasteriser as fallback. Prefs: `rave`
(default false), `ravegpu`.

**OpenGL.** The guest library, from `tools/gl/mkgllib.py`, has the fragment
name `OpenGLLibrary`, so Apple's library must leave Extensions. Calls go
through `NATIVE_OPENGL` to a dispatch table (`gl_functions.inc`, made from
`tools/gl/functions.txt`). `gl_context.cpp` implements OpenGL 1.1, with
vertices on the CPU and triangles through `rave_gpu`.

- At each swap the picture is read back into the guest frame, limited to
  the port's visRgn and clipRgn. QuickDraw over GL, seamless masks and
  screenshots depend on that. The copy is `gl_pixels.h`.
- Early swaps (#9): where it can, a swap sends the read-back with a fence
  (`rave_gpu::FinishLater`) and returns. The picture goes in at the
  program's next call, a VBL (`GLVBL()`) or a gamma change, only into
  pixels the guest has not drawn since. Swaps still wait for the first
  frame, a size mismatch, a region that is not a rectangle, and after a
  picture had to leave pixels to the guest. A window moved or closed in
  between loses that one picture. `GL_SWAP_WAIT=1` makes every swap wait.
- Apple's GLU calls through `glc_cc`, a record of calls in Apple's order,
  which our library provides (#9).
- What is not done (lighting, fog, display lists, the stencil buffer and
  more) is listed at the top of `gl_context.cpp`. Each is logged once when
  used (`Missing()`).

**The AArch64 JIT.** From rcarmo/macemu-jit (ba4a541f), with SheepStation's
W^X helper (70b399bb). Off unless `jit true`.

- A page index finds the blocks a code change touches. The cache is reset
  only when it, or a pool (65,536 blocks), fills. A store check catches
  guest stores over compiled code (Quake III writes code without flushing).
- Blocks chain directly; blr and bctr go through a 16,384-slot jump cache;
  loops chain after a test for interrupts. FP and every display's frame
  buffer are compiled inline.
- The checker build (`-DPPC_A64_JIT_VERIFY=1`) runs each block on the
  interpreter too and compares.
- The guest time base counts from the emulator's start (b7a9dfa1). Counted
  from host boot, Quake III hung once the host had been up 24.8 days.
- Hosts with no `testandset` of their own, AArch64 among them, take their
  spinlocks from the compiler's atomics (#10). Before that, `spcflags`
  updates could be lost.

## Done

On main at 83c63796. Dates are those of the merge or commit.

- 2026-12-07: the fork of kanjitalk755/macemu (GPL-2.0); a macOS arm64
  build against SDL3 booting 9.0.4; the testctl channel.
- 2026-12-07: M1, overlay mode (`screen seamless/overlay`, 7f27bb56); M2,
  one host window per guest window with retained pixels (`screen
  seamless`, 17a51b39), with raise forwarding and the guest hooks.
  `tests/seamless/host_scenario.py` passes its window steps.
- 2026-12-07: desktop mode in a full-screen Space (d88f78f8); 120 Hz
  presents (e4f2c511); interpreter block links (fa4f6a58); compiler
  atomics in `main_unix.cpp` (02cd7c23). Stickies and TaskMaker (256
  colours) work, Graphing Calculator launches, the Kid Pix installer runs.
- 2026-12-08: seamless mode follows the host display (945ebb64); the
  Finder's drag highlight on wide screens (92db4c8b); closed host windows
  freed (e335884b); JIT structure offsets on Windows (83a573cf); the
  shared-folder volume named after its folder (779c9bdf, 8e2a27db).
- 2026-12-09: the AArch64 JIT with per-block invalidation and the checker
  (b270ac1a); one guest display per host display, "model C" (6d632a84);
  the RAVE engine on the GPU (f6de6470); the guest time base from the
  emulator's start (b7a9dfa1).
- 2026-12-10: OpenGL for the guest, and the SheepRazor name (54dc2e30);
  AGENTS.md (0a7db776); icons from the logo (1188d63b).
- 2026-12-10: a signed, notarized build with allow-jit (5201cf96); v0.1.0
  tagged on 9a6cbcc9 as a pre-release; the source folder renamed to
  `SheepRazor/` (74d93b12); the repository made public on GitHub.
- 2026-12-11, #10 (b6c00c97): spinlocks from compiler atomics on AArch64.
  Interrupt flags were being lost, and 9.2.2 guests quit on their own.
- 2026-12-11, #1 (26f3637b): frame presentation. `frameskip` 1 by default,
  a cheaper compare, the quiet compare, pixel buffers on macOS, no torn
  compares during OpenGL writes, a slower window-order read when quiet,
  `SS_FRAME_STATS`.
- 2026-12-11, #3 (6e54f812): seamless fixes. Desktop mode leaves its Space
  reliably and holds windows back; the mouse grab for InputSprocket games;
  one guest display per host display by default, with six depths on extra
  displays; `autodesktop`; the arrangement saved; `SEAMLESS_DEBUG`;
  hostcheck per display and per process.
- 2026-12-11, #4 (48bb55a2): JIT performance. FP compiled, the jump cache,
  chained loops, inline frame buffers, icbi gathering; two block-cache
  fixes that apply to the interpreter too; SRBench in `tools/jitbench`.
  Before the merge, SRBench ran 3.9 times as fast as on main and the
  Quake III demo went from 57 to 94 fps.
- 2026-12-11, #6 (527f7d1e): Windows 11. `SheepRazor.exe` with seamless
  mode (`seamless_windows.cpp`), the cross-build from macOS, testctl
  `debug active`, `hostcheck.py --hostlist`.
- 2026-12-11, #2 (83c63796): game controllers. Each SDL3 gamepad is an
  InputSprocket device in the guest, off by default (`gamepad false`, and
  the driver then refuses to load). The driver, `SheepRazor Gamepad.bin`
  from `tools/gamepad/mkdriver.py`, jumps into `gamepad/gamepad.cpp`
  through `XLM_GAMEPAD_ENTRY` (0x28e4) and `NATIVE_GAMEPAD`, the last
  native op; both are fixed for good. Its elements are SDL's 18 standard
  ones, then any misc, paddle or touchpad buttons; a game's needs are bound
  by kind and label. Hotplug works, a pad SDL lists twice reaches the guest
  once, and a driver or probe from another build is refused
  (`GAMEPAD_STUB_LAYOUT`). `Gamepad Probe.bin` shows the values live, and
  `GAMEPAD_PROBE=test` runs a scripted check with testctl's virtual pad.
- 2026-12-11, #13 (altivec-alias): 23 AltiVec operations in the
  interpreter (merges, packs, high unpacks, vpkpx, vperm, vsldoi, vsro)
  wrote vD before reading every source, so `vmrghw v3,v3,v4` and the like
  gave wrong results. Each now builds its result first, as PocketShaver's
  commit `dee0bc7b` (Sierra Burkhart) does. `SS_ALTIVEC_SELFTEST=1` checks
  62 cases with vD aliased to each source.

## Open faults

Each line gives the fault, then when it was last seen or what covers it.
The detail is in `git show 527f7d1e:PLAN.md`.

- When desktop mode resizes the guest below a camera housing, a window that
  reaches past the shorter height moves up to fit and comes back 1 point
  higher, and the Finder's front window becomes inactive at each switch.
  2026-12-13.
- Seamless mode on Windows has had no real input; clicks may land wrongly.
  Open since #6.
- Host windows on Windows are unchecked since the merge of main: in
  session 0 the window lister sees none. 2026-12-11.
- The main guest display is always the host's primary, so a menu bar the
  guest moves to another display is not shown.
- A host display added after start-up, beyond `displays N`, gets no guest
  display until the guest restarts.
- Desktop mode shows the main display only; windows opened on other
  displays meanwhile are held back until it ends.
- A display with no host display stays on, unseen, at 1024×768 until the
  hooks are in (about 10 s after the desktop appears). 2026-12-09.
- Untested: displays of different scale, three or four displays, Windows
  displays scaled above 100%; on display 2, Monitors' depths, a game and a
  gamma fade.
- The bounded drag compare (#30) has run with two displays only with a
  stand-in for the second host display (testctl `xd 2 host`), not with two
  real ones. `SEAMLESS_DEBUG=dragcheck` checks it. 2026-12-12.
- hostcheck twice found no host windows for about 15 s after a drag, then
  passed. Cause unknown. 2026-12-10.
- `SelectWindow` from the filter with a modal window up: not known to be
  safe; probably should be refused. 2026-12-07.
- Window mode: after the pointer rests, the first move of a pointer that a
  program draws itself (Kid Pix's stamp) still waits out the sleep in
  progress. Moving it after that follows at once. 2026-12-12.
- Guest gamma ramps apply to OpenGL's pixels only (`glgamma`): SDL3 has no
  window gamma.
- A boot crash once in about nine (JIT, RAVE, OpenGL, seamless), before
  the hooks went in. 2026-12-10; not seen in 40 boots with other settings.
- A shut-down did not finish, one in three with the JIT on. 2026-12-11; 17
  later shut-downs finished, the last 3 with the JIT on #5 (#15 in it).
- The RAVE CPU rasteriser runs at half speed with the JIT on (22.5 against
  46.7 f/s). Unexplained. 2026-12-09.
- The JIT compiles and drops blocks at an idle Finder. Accepted.
- The guest's Ticks run at 45–47 a second in background VMs. Addressed by
  #11 (open).
- "Unimplemented trap" at boot from a disk left in use. Addressed by #19
  (open).
- The Finder made a bad access at pc 1085aa88 as an alert came up. Seen
  once, 2026-12-07.
- The first-run Setup Assistant froze once after scripted keys. Not
  reproduced; 2026-12-07.
- testctl: a menu held open with `down` closes within about a second.
- `host_scenario.py`'s pixel compare of the front window fails on the
  current set-up; not looked into. 2026-12-08.
- Gamepads: the N64 controller's Capture and fourth C button (misc1,
  misc2) have elements, but their values are unchecked in the probe; no
  need binds to the extra buttons; InputSprocket's configure dialog has no
  panel for the pad. Windows cross-builds and Linux (#5, AArch64) builds,
  but neither has run. 2026-12-11.
- No Intel or universal macOS build (an x86_64 one passes the instruction
  tests under Rosetta); no run on macOS before 27.
- AltiVec floating point rounds by FPSCR[RN] on every engine, where the
  AltiVec manual (3.2.3) has it always round to nearest. 2026-12-12.
- The dyngen JIT (every x86 host) leaves FPSCR unchanged after fadd,
  fsub, fmul, fdiv and fmadd and its kin, all forms, and gives SSE's
  negative default NaN (`tests/isa/exceptions.txt`, the dyngen and
  mathlib_fmadd lines). On Windows x86-64 these stay on the interpreter.
  The fix follows #28's interpreter FPSCR change, in its own PR.
  2026-12-12.
- Without the JIT (the default), floating point is slower than in v0.1.0.
  AltiVec Fractal Carbon with AltiVec on gives 133 MFLOPS against 1,448,
  and with it off 190 against 260 (scalar FP). The planned fix is the draft
  PR on branch altivec-interp-speed. 2026-12-12.
- A shut-down did not finish within 90 s in 2 of about 20 benchmark runs.
  Not investigated. 2026-12-12.
- The dyngen JIT (every x86 host) quiets a signalling-NaN single on lfs,
  lfsu, lfsx and lfsux, where the interpreter and the AArch64 JIT keep it
  signalling (#28). The JIT's code is as in v0.1.0, which had no x86-64
  build; the interpreter changed. `tests/isa` shows it as 8 differing rows
  on the x86-64 jit legs (run under Rosetta 2, 2026-12-12). The fix is in
  progress.
- Windows x86-64: one shut-down in about 60 crashed (0xC0000005) after
  the CPU had been deleted: the fault handler then read the CPU through
  a null pointer. The handler now logs such a fault's own address
  (`SIGSEGV with no CPU`). Pauses between Quit's steps did not bring it
  back (0 in 20), so the cause is not known yet. 2026-12-12.

## Next steps

What merged work still needs, then the open pull requests on 2026-12-11
and what each has left.

- Gamepads (#2, merged): the hands-on checklist in #2, then a game that
  asks InputSprocket for needs (the Quake III and Oni demos ask none).
- #5 linux-arm64 (#15 merged in on 2026-12-12): a physical display;
  from #15, AltiVec float NaNs and a run on x86 or Windows (it
  cross-builds for Windows).
- #7 newworld (9.1–9.2.2 to the Finder): 1 boot in 22 stalls, a 25 s
  question-mark disk; programs, sound, network, seamless mode on 9.x.
- #8 hardcursor: window mode on the merged build, Retina, a second display.
- #9 macos86 (8.6 guests, GLU, early swaps): main merged in on
  2026-12-11. Left: Linux, Windows, seamless mode on 8.6, the hands-on
  checklist. On 8.6, programs that import OpenGLMemory (Quake III) need
  Apple's OpenGL 1.0 installed beside our library.
- #11 present-rate (guest clock): an idle guest with a tick pending takes
  it instead of sleeping (`emul_op.cpp`). Ticks drift fell from 4–14
  minutes an hour to under 8 s, in hidden window-mode runs. Left: the
  hands-on checklist in #11 (window, seamless, sound, idle CPU).
- #12 seamless-polish: the items that need a full-screen game by hand.
- #13 altivec-alias: a normal boot with the JIT on; Windows and Linux.
- #14 gl-perspective: Direct3D shaders rebuilt with a signing dxc.
- #16 sound-compression: the sound output answers siCompressionFactor
  ('cmfa') with its own uncompressed format, after PocketShaver's
  89e89321. Left: the hands-on check with real output, Diablo II
  itself; small conflicts with #13.
- #17 fullscreen-modes: windows drift a few points per round trip; Windows.
- #18 present-vblwake (merged into #11, to be tested with it), window
  mode: the compare runs 4 ms after each VBL's present, and while the
  guest draws each VBL presents the whole frame (`SS_PRESENT_REPEAT`).
  Left: a game at Millions and Thousands by hand; Windows.
- #19 boot-dirty-disk: a Windows link and run.
- #20 tm-crash (`timer.cpp`: the task walk, new tasks' wake-up times,
  `tests/timer`): the hands-on checklist. Found and not fixed:
  `PrimeTime(0)` reads the 32-bit `tmCount` as 16 bits. The crash that led
  there is set aside: on 2026-12-11 Mixed Mode jumped through a Time
  Manager task's overwritten transition vector, in the application area,
  and the emulator quit. Which program owned the task is not known; the
  timer's warnings go to buffered standard output, so a crash can lose them.
- #23 isa-tests (on #13): recorded results for every instruction. AltiVec
  and the other PowerPC instructions are done. 68k leg: declined by the
  owner.
- #24 altivec-fp (merged): AltiVec floating point by the manual. Done:
  `run.sh check` on every leg of the three x86 hosts and the Pi, and an
  AltiVec program by hand with the JIT on and off. `altivec_fp.py` has run
  on macOS arm64 only. Left: the NJ case.
- #25 isa-x86 (on #23): the tests on Windows 32-bit, Linux and macOS
  x86-64, with dyngen JIT legs; all pass.
- #29 altivec-speed: AltiVec code stays in the arm64 JIT's compiled code
  (vector compare record forms, lvx/stvx, merges, vsldoi, mfvscr and
  mtvscr; NaN lanes and NJ without a C call), and `tests/isa/run.sh
  bench` measures it without a ROM. Left: timed figures, and an AltiVec
  program by hand.

## Planned

### M3: real backing store

Research, time-boxed; M4 does not depend on it. Layer 2 in a guest
extension, with direct-drawing detection and per-application fallback to
layer 1, and host compositing from the per-window buffers. First choose the
guest toolchain (Retro68, or MPW in the guest) and the delivery (the shared
volume, or injected at boot). Start with the one-window prototype phase 1
planned: a window redirected to an offscreen buffer keeps drawing while
fully covered. Exit: on the compatibility set, a covered window keeps
updating in host thumbnails and Mission Control, and the others fall back
without visible breakage; or a written no-go.

### M4: decoration mapping and focus

Phase A (the guest's own controls) first: collapse minimises to the Dock or
taskbar, zoom is limited to the work area, activation is forwarded both
ways (an application switch raises all its windows together), host close
and maximise are forwarded as clicks. Phase B: the host moves and
resizes, with snapping, and sends the final rectangle to the guest.
Keyboard: guest shortcuts go to the guest while a guest window has focus;
host-wide ones stay with the host. Decide whether the guest draws its
windows inactive when host focus leaves it. Exit: each decoration behaves
as specified on macOS and Windows, or has a written fallback.

### M5: Haiku

Haiku x86-64 (the owner's fork). The tree's `BeOS` port is PowerPC only, so
port the emulator through the Unix build and SDL3, with a small Interface
Kit shim where SDL3 falls short (or a native front end if SDL3 fails).
Then the seamless front end, and the M1–M4 checks.

### M6: guest applications as host applications

Each guest application gets its own Dock, taskbar or Deskbar entry, icon
and window group, and can be launched and quit from the host. Likely one
helper process per guest application on macOS and Haiku, fed through the
front-end interface, which passes plain data for that reason.

### NewWorld ROMs and Mac OS 9.2.2

Mac OS 9.1 to 9.2.2 need NewWorld machine support. Decided 2026-12-09
(option B): our own, portable across hosts and architectures, modelled on
SheepStation's New Classic machine (no NanoKernel). SheepStation is a
reference to read, not code to merge: it is one squashed commit, ties to
Darwin and arm64, and asks modified versions to use another name.
Comparing with New Classic found two gaps: Restart, and sound completions
(Kid Pix). The work is in #7.

### Recorded results for every instruction

`tests/isa/run.sh check` compares a digest of every instruction's results
with `tests/isa/baseline.txt` (AGENTS.md, "Instruction results"), so a
change to the interpreter or the JIT that alters any result is named. It
finds changes; it does not show which result is correct. The work is in
#23.

- It runs in the app before the ROM loads (`SS_ISA_TEST`, after
  `SheepMem::Init` in `main_unix.cpp` and `main_windows.cpp`): no ROM, no
  window, about a second. A standalone program could not run the JIT,
  whose compiled code calls the `sheepshaver_jit_*` helpers.
- Rows come from the CPU's decode table; each entry has a row or an
  exclusion with a reason. Done: all 336 entries, 333 with rows (464
  rows with the variants) and 3 excluded (`sc`, the emulator's own
  opcode, and the unknown-opcode entry). 68k leg: declined by the owner.
- Fixed: mtfsb1 cleared its bit instead of setting it, on every engine
  (the JIT leaves it to the interpreter).
- Fixed (altivec-fp): AltiVec floating point follows the AltiVec manual on
  the interpreter and the AArch64 JIT: VSCR[NJ], NaN quieting and
  precedence, vnmsubfp's signs, vrfin's ties to even. The dyngen JIT
  sends these to the interpreter. `tests/isa/altivec_fp.py` checks every
  leg against a model written from the manual. Kept: with NJ set, a tiny
  result that rounds up to the smallest normal stays normal; the manual
  does not say whether NJ looks before or after rounding.
- Found and not yet changed (the baseline records them; the owner wants
  them fixed, after the AltiVec FP faults): with
  `PPC_ENABLE_FPU_EXCEPTIONS` off, FP instructions set
  none of FPSCR's exception bits, nor FI or FR, and mtfsf, mtfsfi, mtfsb0
  and mcrfs leave VX and FEX cleared or stale instead of recomputing
  them. FPRF is skipped whenever VE is set. `sc` skips the next
  instruction. tw and twi are not in the decode table.
- One line per instruction, variant and input class (edge, rand, fp,
  fpx); each case starts from a full state, and the digest covers every
  register and a memory window, over every register-aliasing shape.
- Ways of running: the interpreter and the JIT (AArch64, or dyngen on
  x86), each alone and inside a block. Passing on macOS arm64, Windows
  32-bit, Linux x86-64, macOS x86-64 under Rosetta and Windows x86-64.
  With every instruction compiled, the Windows x86-64 JIT gives Linux
  x86-64's result on every line, FP arithmetic's FPSCR fault included
  (Open faults).
- One baseline, recorded from the interpreter; host differences go in
  `tests/isa/exceptions.txt` with a reason: x87 precision and NaN rules,
  SSE's default NaN.
- Found on x86, not yet changed: the interpreter's mathlib_fmadd (fmadd
  and its kin) never calls fma(), so it rounds twice where clang does not
  fuse it, as on x86 (vmaddfp calls fmaf since #24); GCC's x87 code rounds
  fdiv twice (64-bit precision, then double). The dyngen JIT leaves FPSCR
  unchanged after FP arithmetic. op_cvt_fp2si converts to int64 unchecked,
  so vctsxs and vctuxs saturate large values low. On Linux x86 the
  precompiled dyngen templates need real addressing; under direct
  addressing the JIT's memory accesses miss. The arm64 baseline is wrong
  in fctiw ties (no mathlib_lrint). The zero signs and directed rounding
  of fnmadd and fnmsub, and scalar FP NaN results, follow the architecture
  since #15 (re-recorded 2026-12-12); the x86 rows were checked again
  then, and the scalar NaN rows went; after #24 the AltiVec FP rows went
  too, except those for MinGW's exp2f and log2f and for x87 precision in
  vrsqrtefp.
- Open question: the precompiled Linux x86-64 dyngen templates keep T0 in
  r12, while the non-Apple REG_T0_ID in dyngen-target-exec.h says rbx.
  Which code reads REG_T0_ID there, and is this a latent fault or harmless
  (Linux x86-64's JIT legs pass)?

### Other planned work

- The dyngen JIT on Windows x86-64 (win64-jit): compiles everything but
  FP arithmetic, turned on in seven batches, each with the instruction
  tests and a boot. FP arithmetic follows the dyngen FPSCR fix. Next:
  AltiVec through AVX2 (128-bit VEX, FMA3 checked apart) against SSE,
  for results, speed and code size.
- The AArch64 JIT on Linux: runs on a Raspberry Pi 5 in #5; next a
  physical display, other boards, and seamless mode on Linux.
- Frame presentation fix 3 (present from the redraw thread) and fix 4 (show
  OpenGL pictures without reading them back). Deferred by the owner until
  #9 is merged and Quake III is timed again.
- Displays: follow the host's displays automatically, with no idle cost
  for an extra display where nothing changes.
- Windows: the `WM_MOUSEACTIVATE` difference, scaled displays, RAVE and
  OpenGL in the SDL3 build, 64-bit.
- Linux on X11: a build and a test; Wayland through XWayland.
- Older guests: Mac OS 8.6 (#9), then older.
- Compatibility: play TaskMaker; paint in Kid Pix with sound; a covered
  Graphing Calculator window that keeps redrawing; a soak test; unit tests
  for mask building and stacking.
- Seamless mode: a way to reach desktop items other than Ctrl-F2 and
  aliases; guest menus as a native menu bar where the host has one; file
  drag and drop from the host through the shared volume.
- An Intel or universal macOS build; a hand-drawn 16-pixel icon.
- AltiVec without the JIT (`altivec-interp-speed`). It builds on
  release-0.2.1 (#28 and #29's code), which is not in main yet.
  - The cost: Fractal's Start runs at 133 MFLOPS, against 1,448 in 0.1.0.
    `execute_vector_fp` reads the host flags before each vector FP
    instruction and clears them after (fetestexcept and feclearexcept:
    78k samples, against 13.7k for the arithmetic).
  - The design:
    - Save the flags at the first vector FP instruction of a run, and put
      them back once, where they are next read or raised:
      - in `fpscr_sync`;
      - before the scalar instructions that raise them (`execute_fp_arith`
        with FPSCR, `execute_fp_round`, `execute_fp_int_convert`);
      - before compiled code runs.
    - `fpscr_discard` drops the save. The FP forms of
      `execute_vector_arith` work the same way.
    - Only while the AArch64 JIT and dyngen's `use_jit` are both off; the
      JIT keeps its save once a block.
    - New members go after `fp_last`.
  - Tests: the selftest's "vector flags" segments already run interpreted.
    Add two segments: a vector instruction followed by an inexact frsp, and
    one followed by an fmuls that overflows (the full path). A mutant
    without the put-back in `execute_fp_arith` must fail the interpreted
    leg.
  - This change alone may give about 600 MFLOPS. Reaching 1,448 may also
    need the lane model's `kind` switch hoisted out of the lane loop.
  - A separate fault: scalar FP without the JIT is slower than in 0.1.0
    (Tendril with AltiVec off: 190 MFLOPS against 260). The sample shows
    no flag calls there; the cause is not found.

Out of scope for now: Basilisk II, and moving single guest windows between
virtual desktops.

## Decisions

- **Base:** kanjitalk755/macemu, with cebix/macemu as a second remote
  (2026-12-07). GPL-2.0.
- **Guests:** 9.0.4 first; 8.6 and older later; 9.1–9.2.2 through our own
  NewWorld support (2026-12-09).
- **Hosts:** macOS, then Windows, then Haiku x86-64; Linux through SDL3.
  SDL3 only, wherever SDL is used.
- **Testing:** no CI; builds and tests run locally, and on Windows over
  SSH. No ROM or system software in the repository. The compatibility set:
  TaskMaker (direct drawing), Kid Pix (painting, sound), Graphing
  Calculator (a covered window that keeps redrawing), Stickies (many small
  windows with their own frame).
- **Window geometry:** read from the guest's layer tree (option 1, after
  the phase 1 spike).
- **Windows:** per-window mode, with the guest's decorations and their
  functions mapped; the collapse box will minimise.
- **Backing store:** layer 1 always; a guest extension is allowed for
  layer 2.
- **Applications:** one host application owns all windows at first;
  per-application ownership later.
- **Displays** (2026-12-10): guest displays mirror host displays in number
  and size by default. `displays N`, and the idle cost of each extra
  display, are accepted for now.
- **Quiet threshold** (2026-12-11): the compare and the window-order read
  slow down only after 10 s with no input and no change.
- **JIT:** off by default.
- **Repository** (2026-12-10): GitHub ibraud/SheepRazor, public, with
  Actions off, immutable releases, and rulesets protecting `main` and `v*`
  tags. Release notes list only what changed since the previous tag.
- **Upstream:** nothing is sent upstream before the owner has reviewed it.
