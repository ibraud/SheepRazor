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
  in window mode there is no upload (2026-12-21): a Metal texture lies over
  the frame's own memory and is drawn through SDL's command encoder.
  Seamless mode, whose mask goes into the copy, still uses two IOSurface
  pixel buffers written in turn (`SS_FRAME_TEXTURE`); giving it the mask as
  a second texture is open. Other hosts use `SDL_LockTexture`. On macOS its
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
- 2026-12-21: at 120 Hz every second compare looks only where the frame changed in the last second, and a still second display is compared at every fourth VBL (`SS_COMPARE_COLD`, `SS_EXTRA_COLD`); a host window is redrawn only when its own pixels changed (`SEAMLESS_REDRAW`); rectangle lists in place of the bounding box, and a write barrier, were measured and not adopted.
- `SS_FRAME_STATS=1` reports each step (AGENTS.md).

- Threads (research, 2026-12-22, branch `research/threads`). The
  emulation runs on the first thread, which is also SDL's: it pumps events
  and presents. Outside an idle desktop it is at 90 to 100% of a core and
  no other thread passes 8%; guest code is 68 to 96% of it, JIT translation
  under 1% (1.3% during a boot), NQD under 0.1%. What is left to move is
  the display path in OpenGL programs: 9% of the thread on Apple silicon,
  11% on Windows and 40% on a Raspberry Pi 5 in the Quake III demo. Two
  changes came of it, both on by default since 2026-12-22. On macOS in
  window mode a gamma ramp no longer forces the frame's copy: the draw's
  shader applies it (`SS_FRAME_GAMMA=cpu` copies as before; timedemo
  103.1 to 109.8 f/s). The upload copy and OpenGL's write into the frame
  are done in bands on 4 threads with eight processors or more, 2 with
  four to seven, 1 below (`SS_ROW_THREADS=N`; timedemo 180.7 to 183.7
  f/s on Windows with 4, 22.5 to 24.2 on the Pi with 2; no gain on macOS,
  where window mode uploads nothing and seamless mode little). Not worth doing: asynchronous JIT translation, NQD on workers, sound
  on a thread of its own (it is). Larger and open: OpenGL pictures shown
  without the read-back (fix 4), an OpenGL command queue, presenting from
  another thread (fix 3); they are listed under Later. Our threads are named.

### Host platforms

| Host | State |
|---|---|
| macOS arm64 | Main platform: seamless mode, RAVE, OpenGL and the JIT. |
| macOS x86_64 | The 0.2.0 app is universal (arm64 and x86_64). The x86_64 slice, with SDL3 linked in, passed the instruction tests under Rosetta 2 only (the JIT legs too, since 2026-12-22); no Intel Mac has run it. Under Rosetta 2, 9.0.4 and 9.2.2 boot with and without the JIT (9.2.2 since 2026-12-26; Open faults). |
| Windows (MinGW, 32-bit x86) | `SheepRazor.exe` with seamless mode (#6), built under MSYS2 or cross-built from macOS. |
| Windows (MinGW, x86-64) | Cross-built from macOS. The dyngen JIT runs (#27): templates made at build time, code cache within 1 GB of the executable (ASLR kept) and W^X. Everything is compiled, FP arithmetic included (2026-12-22). On Windows 11 9.0.4 reached the Finder 3 of 3 times, with and without the JIT, at #27's head; the 0.2.0 zip is the same source after the other merges, cross-built and not run there. |
| Linux on X11 | x86-64: 9.0.4 and 9.2.2 boot with no display, with and without the dyngen JIT, on a stock kernel (2026-12-22); no display tried. AArch64 (#5): a Raspberry Pi 5 runs 9.0.4 with and without the JIT, on X11, Wayland and with no display, with sound, slirp, and RAVE and OpenGL through Vulkan; no physical display or seamless mode yet. |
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
- A fault line costs some milliseconds: `fault_where`'s readable checks
  (`dump_word_readable`, `sheepshaver_glue.cpp`) call VirtualQuery, which
  takes about 2.7 ms in a touched 1 GB block such as the guest's. Lines
  are limited to 8 a second, so this is harmless (2026-12-26).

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

**RAVE** (`SheepRazor/src/rave`). `rave.cpp` is the guest's side and draws
through `rave::Renderer` (`rave_renderer.h`); `rave_soft.cpp` (the CPU
rasteriser) and the GPU module behind `rave_renderer.cpp` are the two
renderers, chosen in `NewRenderer()`. The GPU module (`SheepRazor/src/gpu`)
is RAVE's and OpenGL's alike: `gpu.h` and `gpu_draw.h` (targets, textures,
triangles, read-back; no host API named) with `gpu_sdl.cpp` (SDL's GPU
API) behind them. The guest plug-in, from
`tools/rave/mkplugin.py`, only jumps into the emulator: `NATIVE_RAVE`, with
the method number in r12. One engine is registered, as vendor 1 (ATI),
engine 5: Graphing Calculator uses only an ATI engine, and only if there is
exactly one. It draws through SDL's GPU API (Metal, Vulkan, Direct3D 12),
with shaders compiled from HLSL into `gpu/gpu_shaders.h` by
`tools/gpu/mkshaders.py`, and a CPU rasteriser as fallback. Prefs: `rave`
(default false), `ravegpu`.

**OpenGL.** The guest library, from `tools/gl/mkgllib.py`, has the fragment
name `OpenGLLibrary`, so Apple's library must leave Extensions. Calls go
through `NATIVE_OPENGL` to a dispatch table (`gl_functions.inc`, made from
`tools/gl/functions.txt`). The `gl_*.cpp` files implement OpenGL 1.1 and
the 17 extensions of Apple's 1.2.4, as that library behaves, with
vertices on the CPU and triangles through `gpu.h`: `gl_context.cpp`
looks each call up in the tables the others give, one file per concern.

- At each swap the picture is read back into the guest frame, limited to
  the port's visRgn and clipRgn. QuickDraw over GL, seamless masks and
  screenshots depend on that. The copy is `gl_pixels.h`.
- Early swaps (#9): where it can, a swap sends the read-back with a fence
  (`gpu::FinishLater`) and returns. The picture goes in at the
  program's next call, a VBL (`GLVBL()`) or a gamma change, only into
  pixels the guest has not drawn since. Swaps still wait for the first
  frame, a size mismatch, a region that is not a rectangle, and after a
  picture had to leave pixels to the guest. A window moved or closed in
  between loses that one picture. `GL_SWAP_WAIT=1` makes every swap wait.
- Uploads wait in a staging ring and go at the head of the next command
  buffer. Sending the large ones at once was measured on 2026-12-26
  (thresholds 16 KB to 1 MB, gltest's uploads and waits; a probe, not
  kept) and no threshold wins every case on any host. Direct3D 12 and
  Vulkan pay a submit (15 to 25 us) for each upload sent alone; the Pi 5
  gains 4 to 6% on 512 and 1024 uploads and loses up to 2 times on
  smaller ones; Intel's Vulkan on Linux is too noisy to tell; on Metal a
  256 by 256 upload then glFlush falls from 284 to 153 us, but every
  threshold loses 1 to 3% on 512 and 1024 uploads.
- glFinish (`gpu::Wait`) waits for the whole GPU (SDL_WaitForGPUIdle).
  Waiting instead for the fence of the command buffer sent last was
  measured on 2026-12-27 (gltest's waits, a second context and a RAVE
  target drawing meanwhile, and the draw bench; a branch, not merged). It
  pays only with NVIDIA's Vulkan driver on Windows: a glFinish after a
  triangle 53 us instead of 68, and 10 to 17% less with the other two
  drawing. SDL's default there is Direct3D 12, where it gains nothing,
  as on the Pi 5 and on Metal; with Mesa's driver for Intel it takes
  14% longer. SDL's Vulkan back end hands a fence released before it is
  done to the next command buffer: release a fence only once it is done.
- Fixed (2026-12-27): on Direct3D 12 a frame of more batches than one
  command buffer takes is sent in parts, and `flush()` released the parts'
  fences before they were done. SDL handed such a fence to the next command
  buffer, so a read-back sent next came back with the picture from before
  (every time, in a probe on an NVIDIA GPU), and the debug layer reported
  allocators reset while in use. The fences now wait in `parts_sent`
  until they say done.
- Apple's GLU calls through `glc_cc`, a record of calls in Apple's order,
  which our library provides (#9).
- What is not done (lighting, fog, display lists, the stencil buffer and
  more) is listed at the top of `gl_context.cpp`. Each is logged once when
  used (`Missing()`).

**The AArch64 JIT.** From rcarmo/macemu-jit (ba4a541f), with SheepStation's
W^X helper (70b399bb). On by default in a build that has it (`jit false` turns it off).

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
- 2026-12-21 (newworld-perf-dsp): DrawSprocket 1.7.3 swaps by copying its
  back buffer to the screen in its VBL interrupt handler, 60 a second at
  most, and asks for no second video page. The copy costs 1.6 ms at
  640x480x32 on the interpreter and 0.4 ms compiled (nested runs on the
  JIT, and the frame buffer tested third among the JIT's ranges). No
  DrawSprocket hook was made. Guest gamma ramps are still not shown, so
  its fades are invisible. `tools/dsp/mkdsptest.py` measures all this.
- 2026-12-21 (newworld-perf-nqd): `gfxaccel` also draws same-depth copies
  in the Boolean modes and transparent; `tools/qd` checks it against QuickDraw.
- 2026-12-21 (newworld-gamma-ramp): guest gamma ramps are shown (SDL 3):
  the frame, seamless windows and pointer go through what a ramp changes
  from the one Mac OS sets at start-up. `gamma false` turns it off.
- 2026-12-27 (#120, fix/idle-wait-lost-wakeup): a resume that comes before
  SynchIdleTime's wait is no longer lost: a wake-up flag (macOS and Linux)
  or a semaphore (Windows) is kept for the next wait, and two resumes
  before one wait count as one. Evidence: `tests/timer` `test_idle` fails
  on the old code on macOS, Linux (x86-64 and AArch64) and Windows.
- 2026-12-27 (#121, fix/pk-ram-area-base): the pseudo-kernel gives RAM's
  real base (RAMBase, 256 MB where addresses are direct) for MP call 78
  and MPFindVictimPage, where it gave 0. Evidence: `tests/newworld`
  `test_ram_area_base`.
- 2026-12-27 (#134 to #138, sanitizer fixes): undefined behaviour that the
  first UBSan, ASan and TSan runs of the tests without a guest found, all
  fixed: misaligned stores in the fill of a row (`nqd_pixels.h`), misaligned
  loads in the ROM's UniversalInfo search, signed overflow in mulli and in
  `mathlib_isnan`/`isinf`, a data race on testctl's running flag and
  listening socket, and float-to-integer conversions past the range in the
  OpenGL library, which now give AArch64's results on every host (x86 gave
  0x80000000). Evidence: each leg fails on the old code and passes now.
- 2026-12-27 (#139, the Windows clipboard): the text clipboard works again
  on both Windows builds. `GetMainWindowHandle` asked SDL 3 for a Cocoa
  property and so always got NULL, and the 68k scrap procedure ran at an
  address that a 64-bit executable does not give. Evidence: a Windows 11
  guest pastes the host's text, and the host gets the guest's copy, in two
  runs each; before, nothing moved either way.
- 2026-12-27 (#141, `tests/isa`): `check` runs `fp-chains` twice more, with
  fadd, then fdiv and fmul, left to the interpreter, so that compiled FP
  results carried across a block's start are tested. Evidence: a mutation
  that drops the forgetting makes it fail on macOS arm64; the unmutated build passes.
- 2026-12-28 (`gl/gpu-pipeline-prewarm`): the GPU pipelines of 21 common
  OpenGL and RAVE states are made ahead on a low-priority thread when the
  GPU device is made (`GL_PREWARM=0` turns it off), so that a first draw
  no longer waits for the driver. Evidence: `gltest first` on a cold
  driver cache, all nine first draws, from 58 to 62 ms to 7 ms on
  Direct3D 12 and from 124 to 131 ms to 4 ms on Vulkan (each new depth or
  blend state 10 ms to 0.1 ms there), and from 188 to 23 ms on the Pi;
  the thread costs one core 0.36 s (Direct3D 12) or 0.66 s (Vulkan) cold,
  2 to 5 ms warm and on Metal.

### Clean code pass (2026-12-21)

**deps.** `tools/deps/depcheck.py` checks the include graph against six
layers (`tools/deps/layers.json`; AGENTS.md, "Dependencies") and fails on a
violation that `tools/deps/allow.txt` does not list. At 0.3.1: 28 upward
includes (15 in the core, 7 of them to the pseudo-kernel), one ring of 14
modules, 18 upward calls hidden in local declarations.
`tools/deps/REPORT.md` has the numbers per module and the change that
would remove each of the worst; `tests/deps/run.sh` tests the checker. With the
nine branches merged: 27 upward includes, 49 local declarations (98
before), 162 globals shared between modules (161), the same ring; the
three native-op includes moved from the glue to `native_services.cpp`,
and `gamepad_host.cpp` and `SheepRazor/src/video` count as host code.

**RAVE.** The engine draws through one interface with the rasteriser and
the GPU behind it; pixel types are a table (`rave_formats.h`) and the clip
region a header (`rave_region.h`), each with a test. `tests/rave/run.sh`
now runs the whole engine around a pretend guest against recorded results
(AGENTS.md, "GPU, RAVE and OpenGL"). Still open: `rave_gpu.cpp` reads the
`ravegpu` pref and `RAVE_BACKEND` itself, because OpenGL relies on that
through `rave_gpu::Available()`; and the core calls `RaveInit`,
`RaveEntry` and `RaveDispatch` directly instead of through a hook.

**opengl.** `gl_context.cpp` (3,941 lines, one 806-line switch) is now
twelve files of at most 511 lines: calls are handlers in per-file tables
(`gl_calls.h`), the state's types are `gl_state.h`, and primitive assembly
(`gl_primitive.cpp`) and the matrices (`gl_math.h`) need neither a context
nor a GPU. Only `gl_draw.cpp`, `gl_texture.cpp`, `gl_raster.cpp` and
`gl_context.cpp` call `rave_gpu`. `opengl.cpp`'s agl calls are a table too.
`tests/opengl/run.sh` also runs `test_math`, `test_primitive` and
`test_state` (the whole state machine on a pretend GPU; `test_state dump`
prints every draw, to compare two trees). `gltest bench` times the
library's share of a frame. Immediate-mode calls keep their own switch
ahead of the table: the table cost 2.5% there. One fault found and fixed:
glArrayElement with a normal array turned GL_NORMALIZE off. Open: a list
does not copy the data of glRasterPos*v.

**Seamless and the test channel.** No behaviour changed. `seamless.cpp`
(1,674 lines) is now five files: the window tree read through a
`GuestMemory` interface (`seamless_guest.cpp`), the guest hooks
(`seamless_hooks.cpp`), what needs neither guest nor host
(`seamless_pure.cpp`: regions, the base mask, the pixels a host window
keeps, stacking), and the glue. `HostFrame` and `Update` are named steps;
the test channel is a command table (`testctl_commands.cpp`) apart from
its socket. No function is over 80 lines (7 were; the longest was 467).
`tests/seamless/run.sh` runs 6 test programs where it ran 1. What
seamless mode and the test channel ask of the video code is declared in
`seamless_platform.h` and `testctl_host.h`. `hostcheck.py` could not pass
on a VM started with `SEAMLESS_DEBUG=space`, whose host windows are held
back; it can now (see "Core hooks" below).

**sdlvideo.** `video_sdl3.cpp`'s parts that need no SDL window moved into
units of their own under `SheepRazor/src/video/`, each with a host-only
test in `tests/frame/`: `frame_stats` (SS_FRAME_STATS), `frame_compare`
(when to compare, and the banded compare), `gamma_ramp` (the table made of
the guest's ramp) and `frame_upload` (the copy into texture memory, and the
two pixel buffers written in turn). Its long functions (`seamless_tick`,
`init_sdl_video`, `present_sdl_video`, `VideoInit`, `handle_events` and
five more) are now sequences of named steps. `video_host.h` declares what
other modules call in it; they still declare those themselves. The seamless
glue (some 2,100 lines) is still in the file, and upstream's
`update_display_static` and `event2keycode` are as they were.

**newworld.** `pseudo_kernel.cpp` is split by concern (`pk_rom`, `pk_map`,
`pk_records`, `pk_mp`, `pk_mp_calls`, `pk_selftest`, `pk_log`); the MP
services are a class (`pk_mp.h`) that reaches the machine only through
`PkHost`, with one handler per service in a table. The sound hardware's
DBDMA channel and codec registers are classes too (`dbdma_channel.h`);
`awacs_dbdma.cpp` keeps the thread, the interrupt and SDL. Both are
tested without an emulator (`tests/newworld/run.sh`). The core's calls of `Pk*` and `Awacs*` now go through a table ("Core
hooks" below). Left: `gKernelData2` and `vm_bulk_also` have no header.

**core.** `gfxaccel.cpp`'s pixel work is in `nqd_pixels.h`, tested against
a pixel-by-pixel reference (`tests/gfxaccel/run.sh`). `PatchROM` is
tested without a ROM: `tests/rompatch/run.sh` patches made-up images
that hold only the strings the installers look for, and compares digests
of the result. With that, `rom_patches.cpp`'s long installers and
`EmulOp` are split into named functions. RAVE, OpenGL and the game
controller driver reach the CPU glue through a table of native services
(`thunks.h`, `native_services.cpp`). Left: the JIT self-tests are still
in `sheepshaver_glue.cpp`; `DoPatchNameRegistry` is one function.

**Core hooks (2026-12-22).** The core (`sheepshaver_glue.cpp`,
`emul_op.cpp`, `rom_patches.cpp`, `name_registry.cpp`, `video.cpp`) no
longer includes the pseudo-kernel's, the sound hardware's, seamless
mode's or OpenGL's headers. It calls them through two tables it owns
(`core_hooks.h`: `NewWorldHooks`, 19 entries, and `SeamlessHooks`, 5),
which `PkRegister()` and `seamless::RegisterCoreHooks()` fill at the top
of `InitAll`; until then, and in a build without them, the tables hold
functions that do nothing, so no call tests a pointer. "Is this a
NewWorld machine" is a flag the core reads inline. OpenGL hears of a new
gamma ramp through `VideoSetGammaListener`. Upward includes 27 to 16
(the core's 12 to 1, the glue's of `my_sdl.h` for the event pump), local
declarations 49 to 37, headers that need `sysdeps.h` first 48 to 35;
`tests/hooks/run.sh` tests the tables. jitbench and boot times are within
the run-to-run spread of the tree before. `call_macos` to `call_macos8`
are declared in `cpu_emulation.h`, not in each host's `sysdeps.h`. Three
questions the clean pass left, answered with evidence:
(1) the Native QuickDraw row length is an `int` where upstream's fill kept
it in an `int16`. Kept: nothing a guest draws comes near 32767 bytes (a
PixMap's rows are at most 0x3FFE; the longest seen at 1800x1150 in
Millions was 7204), the 16-bit length wraps and crashes from 32768 on,
and `tests/gfxaccel` now has rows that long. `SS_NQD_STATS` prints the
extremes. (2) `MPExitCriticalRegion` by a task that is not in the region
is refused with `kMPInsufficientResourcesErr` and changes nothing, as
Apple's reference says; the owner is known by the key the guest's MP
library passes. In a 9.2.2 boot with QuickTime Player, all 681 entries and
exits were the blue task's with key 1 and none was refused, so the check
is kept; a refusal now shows in `PK_LOG`. (3) `hostcheck.py` on a hidden
guest: the window server lists no window that is held back, so it failed
every time. The emulator now lists the host windows it keeps (testctl
`seamless windows`), and hostcheck compares those with the guest's when
windows are held back. That makes a hidden run a check of what the
emulator makes of the guest's windows; what the host does with shown
windows still needs a visible run. Left: `native_services.cpp` includes
`rave.h`, `opengl.h` and `gamepad.h` until those register themselves;
the event pump in `HandleInterrupt`; `vm_reserved_area` and
`vm_reserved_at` have no header.

The merged tree stopped on 64-bit Windows with the JIT on (9.2.2 after the
desktop): the dyngen JIT called the QuickDraw hooks, which return `bool`,
as functions returning `uint32`, and the split `NQD_bitblt_hook` no longer
happened to clear the rest of the register. The JIT now calls wrappers
that return `uint32` (`sheepshaver_glue.cpp`). No test without a guest
finds this: it took a boot on the dyngen JIT.

**jit.** The AArch64 JIT was one file of 6,478 lines with a `compile_one`
of 2,928. It is eleven files now, each using only those before it (stats,
blocks, emit, fpsupport, the six instruction families, then `a64-jit.cpp`):
one emitter function for each instruction, found through tables by opcode;
`a64-jit-regs.h` for the register conventions; `a64-encode.h` for the
instruction words that have names. No function is over 80 lines. The
emitted code is the same word for word: `tests/jit/run.sh emit` compares a
digest of it before and after a change, and `run.sh encode` checks the
encoders against an assembler's words.

**gamepad and tools.** `gamepad.cpp` is split by
dependency: `gamepad_stub.h` (the stubs' numbers), `gamepad_model`
(the rules, no SDL or emulator headers), `gamepad_host` (SDL, behind
`gamepad_host.h`), `gamepad.cpp` (the driver) and `gamepad_probe.cpp`.
The guest-program tools share `tools/common/macfile.py`, the ISA
checkers `tests/isa/isa_dump.py`. New tests: `tests/gamepad`
(`test_model`, `test_driver`) and `tests/tools`; `tests/README.md`
lists every test folder. No behaviour changed.

### Fix wave (2026-12-22)

Eleven branches, merged on `integration-fixwave` for testing. One
paragraph for each area; the numbers are in the branches' commit
messages.

**Window state** (`fix/no-window-restore`). On macOS the app refuses the
window state the system saves (`disable_window_restoration`): after a
crash or a kill, the next start no longer waits in a "reopen windows?"
alert, which had held hidden test launches.

**x86 JIT floating point** (`fix/x86-jit`). The dyngen JIT gives the
interpreter's results on every x86 host. lfs and its kin send a NaN or an
infinity through the interpreter's load. fadd, fsub, fmul, fdiv and
fmadd and its kin are compiled by `gen_x86_fp_arith` (SSE2), which leaves
the FPSCR as the interpreter does and sends unusual results to the
interpreter's handler; `SS_JIT_FP_INLINE=0` brings the precompiled ops
back. The deny list's default is `none` on every host. `reg_T3` no
longer moves `powerpc_cpu`'s later members between files on x86-64.
`tests/isa/legs.py` compares each JIT leg with the interpreter's: 0 of
43456 cases differ on macOS x86_64 (Rosetta 2), both Windows builds and
Linux x86-64. Left: on 32-bit x86 the compiled operations round once
where the interpreter's x87 code can round twice.

**x86 JIT floating point, speed** (`perf/lazy-fprf`, 2026-12-23). The
inline FP arithmetic leaves FPRF to whoever reads it (`fprf_sync`, from
the result's bits), writes no FPSCR record where the next operation of
the block replaces it unread (`jit_fp_record_dead`;
`SS_JIT_FP_ELIDE=0` writes them all), and sends an exact zero back
inline. Against the precompiled ops, which leave FPRF, FR and FI wrong,
a guest's FP loop now takes 1% to 2% more time on an Intel CPU (it
took 25% more) and 40% less on an AMD one on Linux, 22% less on 64-bit
Windows and 61% less on 32-bit Windows; the whole benchmark is within
2% on Intel and 12% to 53% shorter elsewhere. Inline stays the default
on every x86 host. New sequence tests `fp-fprf` and `fp-chains` in `tests/isa`
compare compiled runs of FP instructions with interpreted ones. Left:
on 32-bit x86, 40 of `fp-chains`' 40000 runs differ, from the
interpreter's x87 double rounding (`tests/isa/exceptions.txt`, its x87 rows).

**Linux x86-64 JIT** (`fix/linux-x86-jit`). The dyngen JIT runs on a
stock kernel with configure's defaults: direct addressing 64 KB up, the
ops compiled at build time with that offset, the guest's areas reserved
at start-up (`vm_low.h`, `tests/vmalloc`). Fixed on the way: a buffer in
dyngen one byte short; `op_jump_next_A0` laid out past its `ret`;
`op_execute` saving four of the five registers the ops keep;
`spin_unlock` in `Unix/sysdeps.h` written before the store it guards
(`tests/spinlock`). 9.0.4 and 9.2.2 boot with the JIT on Arch Linux and
on Ubuntu under WSL2; the 9.2.2 fault at the Finder's start is under Open
faults. Left: 32-bit Linux x86, a display, seamless mode.

**Windows and the boot check** (`fix/win64-next`). 64-bit Windows answers
a memory fault in a function called from compiled code, so
`SS_JIT_DENY=all` boots (`tests/sigsegv/win64_chain_test.cpp`). The
shut-down crash of 2026-12-12 was the test channel answering after the
RAM was gone: `TestCtlExit()` closes it first, on every host.
`tests/boot/run.sh` boots a guest again and again and counts what went
wrong (AGENTS.md, "Boot check"). On Windows the ROM file is opened
shared, alerts go to standard error, and an exception nothing answers
prints its thread and call chain. vmaddfp and vnmsubfp round once in
builds linked with msvcrt.dll.

**Time Manager** (`fix/timer-tasks`). Six faults fixed, each with a test
(`tests/timer`, `tools/timer`); the macOS timer thread waits in a
kqueue. The list and what is left are under Next steps, #20.

**Guest faults** (`fix/illegal-insn`, `fix/strict-mode`). One switch,
strict mode (`strict_mode.h`): on, a guest illegal instruction, a bad
access, a pseudo-kernel halt, a bogus EMUL_OP or NATIVE_OP selector and a
JIT table the JIT would repair end the process where they happen, with
the registers and a core or crash report. It is on in development builds
(Xcode's Debug configuration, `configure --enable-strict`); the prefs
item `strict` and then `SS_STRICT` override the build either way
(owner's decision, 2026-12-23). Release builds keep `ignoresegv` and
`ignoreillegal` true and log the first fault at each place, a few lines
a second at most (`fault_sites.h`), with a count when the emulator
quits; `SS_FAULT_LOG=1` prints every one. The interpreter, both JITs and
every host's memory-fault handler ask the same two functions
(`FaultIgnored`, `FaultStop`). The 9.1 to 9.2.2 systems get a "mac-io"
registry node, whose lack made a system task read at 0x15038.
`tests/fault/run.sh` raises each kind without a guest, in both modes;
the boot check runs with both items false. The AArch64 JIT's helpers for
loads and stores outside the areas it tests in line make the access and
let it fault, as the interpreter does (`fix/jit-safe-access`,
2026-12-24): before, they asked `mincore` first and left the access out
where no page was mapped, which on Linux dropped it with nothing said,
strict mode or not (macOS's `mincore` does not tell, so the fault was
taken there). A load that is stepped over now gives 0 on AArch64 hosts
too, in general, FP and vector registers, with the JIT on and off: the
skipper there only moved the pc on, so the guest read what the host
register happened to hold (x86 hosts already gave 0), and a pre- or
post-indexed access that is stepped over writes its base register (a
loop of such stores never ended: GCC makes one of stvx's four words).
`tests/sigsegv` checks both on Linux AArch64. Since 2026-12-25
(`fix/a64-skip-lane-atomic`) the same for lane and replicate loads (a lane
load clears its lane alone), exclusive, acquire and atomic loads, compare
and swap and a store exclusive's status, which the skipper left as they
were; `tests/sigsegv` runs on macOS too. Found on the way,
not changed: on 64-bit Windows the guest can read and
write everything from 0 to 0x60000000, so an access between the RAM and
the ROM does not fault there. What was run and the one fault left are
under Open faults. The x86 skipper now also steps over a move of a
constant into memory, as the dyngen ops' dcbz writes its zeros on
macOS x86-64 and 32-bit Windows: a dcbz outside memory under that JIT
ended the emulator (`fix/x86-skip-mov-imm`, 2026-12-25). An instruction
the AArch64 skipper does not know is still stepped over in a release
build, but now with a line that gives its bytes, once for each such
instruction (`fix/a64-skip-unknown-line`, 2026-12-25).

**Core hooks** (`fix/core-hooks`). The core reaches the pseudo-kernel,
the sound hardware and seamless mode through two tables
(`core_hooks.h`, `tests/hooks`); the detail is under "Clean code pass",
"Core hooks". `hostcheck.py` passes on a guest whose windows are held
back. The merge added to the table what the other branches had called
by name: the slice-end test (`slice_due`), the mac-io node's address
(`macio_base`), and whether an interrupt came inside a nested run.

**MP tasks** (`fix/mp-preempt`). On 9.1 to 9.2.2 the MP tasks and blue
share the CPU in slices, by weight (MPSetTaskWeight is new), from Apple's
Multiprocessing Services documentation and a public note by the
NanoKernel's author. Ours, not confirmed anywhere public: a slice of
10 ms for weight 100 (`SS_PK_SLICE_MS`); blue is not switched out while
the 68k masks interrupts; a weight out of range is clamped. A task that
wakes runs when blue's slice ends or blue waits. `SS_PK_PREEMPT=0` is
the kernel as before. MP Probe (`tools/mp`) on 9.2.2: two tasks end
together where one ran after the other, and both finish beside a main
task that never yields, where neither started. The second CPU is still
open.

**rave-gpu.** The GPU drawing that RAVE and OpenGL share is a module of
its own, `SheepRazor/src/gpu` (moved from `rave/`; namespace `gpu`): the
interface is layer 2 and includes nothing of the tree, `gpu_sdl.cpp` is
the host leaf, and `ravegpu` and `RAVE_BACKEND` reach it through
`gpu::Forbid` from `RaveInit` and `GLInit` instead of being read there.
`rave` is out of the ring of modules. Fixed: `glRasterPos*v` in a display
list keeps its values; a stencil buffer on GPUs without a 32-bit float
depth with one (the Raspberry Pi 5: 24-bit depth then); the Direct3D 12
shaders have the second texture unit and rq. Every generator of guest
files uses `tools/common/macfile.py`, their files byte for byte as
before (`tests/tools`, 30 tests). The guest-free tests of RAVE and OpenGL
(`tests/rave`, `tests/opengl`, gputest, gltest) now build and pass on
macOS (Metal), Linux x86-64 and AArch64 (Vulkan), and Windows 11 as
64-bit and 32-bit builds (Direct3D 12 and Vulkan, over ssh): gltest 272
of 272 on each. Not done: a guest with RAVE or OpenGL on Direct3D 12 or
on Linux after these changes; a further split of `gpu_sdl.cpp`. gputest, the shaders and
`mkshaders.py` are in `tools/gpu`.

**Threads** (`research/threads`). Our threads are named. On macOS in
window mode the draw's shader applies a gamma ramp (`SS_FRAME_GAMMA=cpu`
copies as before); the upload copy and OpenGL's write into the frame run
in bands on up to 4 threads (`SS_ROW_THREADS=N`). The measurements and
what was set aside are under "Frame presentation" and "Later". A pool of
band helpers is never destroyed (its destructor is deleted): the helpers
wait on it for good, and the frame test hung on Linux when its pool left
the stack.

**Mac OS 9.1 to 9.2.2 in the documents** (`fix/docs-newworld`). README
and AGENTS.md say how to install and run them. Checked on macOS: a
retail 9.2.2 CD image boots with the ROM file from its own System Folder
(NanoKernel v02.27) and installs onto an HFS disk; the ROM kinds do not
mix with 9.0.4. Open: with "Update Apple Hard Disk Drivers" ticked the
installer never leaves that step; with it cleared it still stands still
for 1.5 to 10 minutes and then goes on (the stall with the JIT on is
under Open faults); a CD image open in one emulator is no CD to a
second. (The v02.27 ROMs' question mark for 25 s at every start is gone:
next paragraph.)

**Network search at start** (`fix/netboot-227`, 2026-12-23). The 1 s
timeout for the ".LANDisk" search (2026-12-20, below under "NewWorld ROMs
and Mac OS 9.2.2") was applied for NanoKernel v02.28 only, though the
search's sixteen bytes and the driver's name are the same in every ROM
file tried: Mac OS 9.1's (v02.21, at 0x366a), 9.2.1's and both 9.2.2
ones (v02.24 and v02.27, at 0x35ba) and the eMac's (v02.28, at 0x367a).
The patch now goes by those bytes alone. Installed 9.2.2 with the v02.27
ROM, JIT on: the Finder starts at 8.4 s, not 32.4 s (5 boots each); the
v02.28 ROM is unchanged at 8.1 s. No stall in 12 boots to a still desktop
and a clean Shut Down with each of the five ROM files. `tests/rompatch` now runs
the pseudo-kernel's patch list too, on made-up images with the search at
each ROM's place.

**Linux x86-64: FP speed and the 9.2.2 start** (`fix/linux-fp-start`,
2026-12-23). The dyngen JIT's own FP arithmetic stays the default on
every x86 host (`SS_JIT_FP_INLINE=0` brings the precompiled ops back).
Before the lazy FPRF (`perf/lazy-fprf`, above) the own code lost 13% of
SRBench on an Intel Tiger Lake and won 10% on an AMD Zen 4, both under
Linux: its FPRF update chained the FP instructions through memory. The
lazy FPRF and the exact zeros handled in line took that away; the
numbers since are in that paragraph. Found on the way to the 9.2.2
Finder-start fault, and fixed: the fault handler stepped over no SSE
move, so a guest vector or FP store outside memory ended the emulator
with nothing said (`tests/sigsegv/run.sh`); vctsxs and vctuxs saturated
large values low and vrfim gave -0 for +0 on x86 hosts; the Ethernet
receive interrupt allocated from the system heap at every start (the
boot check now runs with `ether slirp` and fails on the emulator's
warning); a native context ended by an interrupt came back with other
vector registers. The fault itself is the next paragraph's.

**Slirp's frames to the guest** (`fix/slirp-frames`, 2026-12-25).
Found while tracing the 9.2.2 shut-down stall (Open faults), and not its
cause. On Unix the frames slirp sends the guest go through a pipe, which
keeps no boundaries: a read took every frame written since the last one
as one frame, and the guest lost those behind the first. In 29 traced
starts the guest lost the FIN of 49 of 53 closes, and slirp sent it again
later. Each frame now goes with its length, and is read whole.

**Slirp's slow timer** (`fix/slirp-timers`, 2026-12-25). Slirp's TCP
timers count its slow timer as two a second, but it ran every 5 ms, since
an upstream change of 2006 shortened the wait in select with the same
constant: TIME_WAIT lasted 100 ms instead of 10 s, a connection whose far
end had closed was dropped 6 s after, and one the host had not made
within 0.75 s was dropped. It runs every 500 ms again; the wait stays at
5 ms. Lost segments now come again after 1 s or more, not 30 to 170 ms.

**Frames the guest has no memory for** (`fix/ether-refused-frames`,
2026-12-25). Open Transport's allocb refused 221 of the guest driver's
2936 calls in a 4-MB download, and the driver dropped those frames; with
the 1-s resend above, the download took 70 s instead of 12. The
driver's allocb now goes through a native op, and a frame it had no block
for is given again every 2 ms, for up to half a second (Unix and
Windows): 10 to 12 s.

**The 9.2.2 start fault: the guest Ethernet driver** (`fix/ether-alloc`,
2026-12-24). The Finder-start fault on Linux x86-64 (1.5% of starts
with the dyngen JIT) was the guest Ethernet driver's (upstream's,
`EthernetDriver/`): it calls NewPtrSys at deferred-task time when Open
Transport adds a multicast address. In the failing start that came
while an Ethernet interrupt held the Memory Manager's native code
stopped in a free-list update, and the heap was left damaged. The
driver also frees an address inside a block it has already freed. The
emulator now serves the driver's NewPtrSys and DisposePtr from its own
memory (`ether.cpp`): 0 of 408 starts failed with it, 6 of 408
before. The JIT, the cache size and the ops' lengths only moved the
timing.

**Interrupts the guest cannot take yet** (`fix/keep-pending-interrupt`,
2026-12-25). An interrupt that came while the guest had interrupts
disabled or was in the nanokernel was dropped until the next 60 Hz
tick. Nanosaur 1.1.6 on Mac OS 8.6, whose 2D screens call 68k-glued
Toolbox routines all the time, got 10 to 30 ticks a second, slow fades
and missed key presses. The request is now kept for up to 4 ms and
taken as soon as the guest can (`sheepshaver_glue.cpp`): 60 ticks a
second in every start. The long stall at the credits first reported
did not come back on either build.

**The audio interrupt and the sound component's calls**
(`fix/audio-interrupt-defer`, 2026-12-25). The Kid Pix store fault on 9.0.4
(Open faults, guest faults) came from the audio interrupt: it runs
Apple's mixer, and it was taken while the guest was inside a sound
component call that the emulator had handed on to the same mixer. It
now waits until the call returns, or 100 ms (`emul_op.cpp`). With the
interrupt forced into every call, 8 of 8 starts faulted before, 0 of 60
after; natural starts, 1 of 130 before, 0 of 136 after.

**Interrupts before the Time Manager** (`fix/pk-early-irq`, 2026-12-25).
The 9.2.2 ROM's start code times the CPU with four counting loops, run
with the 68k's interrupts unmasked and a level-1 handler of its own that
does not return but goes on where the test's next step should be. The
pseudo-kernel posted our host tick as level 1 from the first one, so a
tick that came between two loops ran a step twice and sent the 68k
astray (about 1 start in 800 on Linux x86-64). Host interrupts now wait
until the boot's first InsTime, where its 60 Hz work starts. A level
forced between the loops ended every start before (22 of 22) and none
with the fix (11 forced; 24 of 24 starts reached the Finder). The
test's four counts now all reach their end, as three of the four did in
every start before.

**Heap calls at interrupt time** (`fix/interrupt-level-alloc-check`,
2026-12-25). The emulator's calls into the guest's Memory Manager
(`Mac_sysalloc`, `Mac_sysfree`, FindLibSymbol, the OS traps that allocate,
the Ethernet driver's fallbacks, the gamepad's InputSprocket calls) say
when they come in `emul_op_irq`, inside an interrupt taken from native
code or an EmulOp, or while the pseudo-kernel keeps a native context
(`GuestHeapCall`, `macos_util.cpp`); strict mode stops there. It found
the Ethernet driver's NewPtrSys again when that was sent back to the
heap, and nothing else in boots and programs on 9.0.4, 9.2.2 and 8.6.
The gamma tables, AWACS and the gamepad's interrupt work make no such
call; 9.2.2 keeps 60 ticks a second under a Toolbox loop. Not seen: an
interrupt taken in the 68k emulator.

**FindLibSymbol at level 7 at start-up** (2026-12-27). The three
`Memory Manager call FindLibSymbol() ... with the 68k at level 7` lines
at each start of 9.0.4 and 8.6 are seven lookups by one EmulOp,
`OP_NAME_REGISTRY` (`PatchNameRegistry`, `InitCallUniversalProc`), put
over the ROM start code's own `_NameRegistry` call: tick 0, no interrupt
nested, interrupts masked by that code. Nothing can interrupt there (the
68k takes the emulator's level-1 interrupts only below level 1), and the
ROM's own call, which allocates, comes at the same place: harmless.
9.2.2 enters it at level 0 and gives none. Since
`fix/heap-call-report-start-up` the EmulOp marks its calls
(`GuestHeapStartUp`, `heap_call.h`) and the lines no longer appear, so
any level line is news; `tests/fault` checks the rule. The boot check
fails on one (`test/boot-counts-heap-call-level`).

**The instruction-cache sync after many writes**
(`fix/a64-icache-invalidate-written-granules`, 2026-12-26). The AArch64
JIT kept 256 written ranges between two syncs; past them it invalidated
the whole 64 MB cache, 11 to 13 ms on a Mac with interrupts waiting.
A 9.2.2 boot did it 11 times: 8 range drops of 280 to 3242 blocks and
3 full flushes (block table or cache full). Writes past the ranges now
mark 128-byte granules, and only those are invalidated
(`a64-jit-written.h`, `tests/jit/run.sh written`);
`SS_JIT_ICACHE_GRANULES=0` restores the old sync. Sync time a boot,
about 30 ms against 149. Left: four large syncs a boot (full flushes'
unlinks), 6.5 to 8.4 ms each, nearly all in the barriers of one call a
granule; one set of barriers a sync is next.

**One set of barriers a sync** (`fix/a64-icache-barriers-once-per-sync`,
2026-12-26). The sync now cleans every range and run, waits once,
invalidates them all, and waits once (`a64-jit-icache.h`); on Linux
each pass only where `CTR_EL0` says the host needs it, on macOS as
`sys_icache_invalidate` does. 58,500 runs of one granule take 1.9 ms
against 8.7 on the Pi, 1.6 to 2.6 against 9.7 to 13.9 on a Mac.
`SS_JIT_ICACHE_BATCH=0` restores one call a run; `tests/jit/run.sh
icache` checks the sync on the host itself.

**The register cache across bc** (`fix/a64-register-cache-across-bc`,
2026-12-25). The AArch64 JIT's register cache was off in every block
with a bc, a rule from when a bc could branch within its block; a bc
now ends its block and both its exits write the cache back, so loops
that end in bdnz or a compare and branch keep their registers.
SRBench's crc loop is 19% faster, its total 6%; the Quake III
demo's frame rate shows no difference beyond its spread of about
2.5%. `SS_JIT_REGCACHE_BC=0` restores the old code.

**A compare's CR field in 9 instructions** (`perf/a64-cr-field-build`,
2026-12-25). The AArch64 JIT built the CR field of cmp, cmpl, cmpi and
cmpli, and a record form's CR0, in 14 to 18 instructions after the
compare, from three CSELs of constants, a shift and a mask; it now turns
the flags into 0, 1 or 2 with CSET and CSINC and shifts one bit by that,
in 9, and an immediate that fits goes into the CMP itself. SRBench's
total: 2.7% faster on the Pi, 0.3% on a Mac, where the crc loop is 1.1%
slower, inside the gap between the two speeds it runs at there.
`SS_JIT_SHORT_CR=0` restores the old code.

**A CR bit tested in one instruction** (`perf/a64-branch-cr-bit-test`,
2026-12-26). bc, and bclr without a CTR test, loaded the CR word and
took their bit out with a MOVZ, a shift and an AND before testing it;
they now test it in the word with one TBZ, TBNZ or TST, and a compare or
CR0 build just before leaves the word in a register, so the load goes
too. bdnz and bdz with a CR bit test CTR with CBZ or CBNZ beside it.
3 to 8 instructions fewer in 599 of the emit digest's 4572 blocks;
SRBench's total 2.7% faster on the Pi. `SS_JIT_CR_BIT_TEST=0` restores
the old code.

**FPRF left to its reader in the AArch64 JIT: tried, not taken**
(`perf/a64-fp-record-elision`, kept local, 2026-12-27). The x86 JIT's
lazy FPRF (`perf/lazy-fprf`) brought to the AArch64 JIT: FPRF left in
the record with the result's bits for `fprf_sync`, a record that the
next FP operation of the block replaces unread jumped over, and the FP
stubs putting back the FPRF a jumped-over record would have given. No
result changes (tests/isa, whose FP chains gain 24000 runs over such
records, and legs, in both settings, on a Mac and the Pi). On the Pi 5
SRBench's mandel runs 17% faster (its total 9%, 4 rounds) and the
scalar FP loop 5%; on a Mac mandel runs 1.3% slower (8 rounds) and the
scalar loop 1.2%, over the 1% limit. `SS_JIT_FP_LAZY_FPRF=0` (a switch of that unmerged branch) and a
code-placement control come out level with main there, so the loss is
in the new code. Mandel gives 25.6 million exact zeros a run, each
handed to the interpreter (the x86 JIT keeps them in line), and its FPRs
go through memory between operations: those two, and a record left out
with no jump (known before the operation is emitted), are to be measured
each on its own first. Open: whether the Pi's gain is worth a default
that differs by host.

**A zero FP result in line in the AArch64 JIT**
(`perf/a64-fp-exact-zero-inline`, 2026-12-27). The first of the three
ideas above, measured alone from main. The scalar FP arithmetic and frsp
handed every zero result to the interpreter; the operation's stub now
finishes it (FPRF for a zero of its sign, then the usual record and
store), except while OE or UE is set. No result changes (tests/isa, whose
FP chains gain 20000 runs weighted to zeros and their signs, and legs,
in both settings, on macOS and on a Raspberry Pi 5). SRBench's mandel
takes 8.4% less time on Apple silicon (its total 4.3%, 8 rounds) and
10.4% less on the Pi (its total 5.0%, 4 rounds); the scalar FP loop runs
3.1% and 3.2% faster. `SS_JIT_FP_ZERO=0` restores the old code.

**The last FP result kept in a host register in the AArch64 JIT**
(`perf/a64-fp-forward`, 2026-12-27). The FPRs that go through memory
between operations, one of the three ideas of the FPRF entry above, in
its smallest form, measured alone from main. An FP arithmetic
instruction straight after another in a block takes an operand that is
the other's result from the host register that still holds it, instead
of loading it from the guest's FPR in memory; the result is still
stored, and the stub of an operation left to the interpreter loads it
back. Anything else in between, and a block's start, forgets it. No
result changes (tests/isa, with the FP chains made to leave records
unread, and legs, in both settings, on macOS and on a Raspberry Pi 5).
SRBench's mandel takes 17.6% less time on Apple silicon (its total
8.7%, 8 rounds); on the Pi it is level (0.6% more, its total 0.3% more,
6 rounds). The scalar FP loop runs 8.9% and 2.3% faster. Letting the
operation read D0 itself, with the record's copy off its chain, gained
more on Apple silicon and lost 1.5% on the Pi, and was not taken.
`SS_JIT_FP_FORWARD=0` restores the old code. Why the Pi does not gain:
the next entry.

**The forwarded FP operand read in place, and the FPSCR in a host
register: tried, not taken** (`perf/a64-fp-forward-2`, kept local,
2026-12-27). The operation read the forwarded result where it was, in D0
or D4 by turns, with no copy: SRBench's mandel took 4.1% less time on
Apple silicon (its total 2.0%) and 2.2% more on the Pi (its total 1.1%),
6 rounds each. With no forwarding at all (`SS_JIT_FP_FORWARD=0`) the
Pi's mandel takes 1.3% less time than main's, though its scalar FP loop,
one long chain, runs 2.2% slower. A form per host was declined: more
risk and testing than the Mac's gain is worth. On the Pi's Cortex-A76,
eight dependent fmul in the JIT's sequence take 12.1 cycles each with the
operand loaded, 7.9 with main's copy, 7.8 read in place, and 7.7 with the
FPSCR also kept in a register, at 2.8 to 2.95 instructions a cycle with
few back-end stalls: past main's copy the bound is the number of
instructions, not the operand's or the FPSCR's chain. A guess at why no
forwarding wins there: mandel's chains are short, so the A76 hides the
reload of a just-stored FPR, and what forwarding adds costs issue slots;
it does not explain why reading in place, with fewer instructions than
main, loses (code layout alone moves the Pi by about 1%). So the FPSCR in
a register was not built, and more FPRs kept in host registers is not
pursued.

**The AArch64 JIT's block report and the guest's FP flags**
(`fix/a64-jit-report-host-flags`, 2026-12-27). The report the JIT
prints every 100,000 compiled blocks, with or without `SS_JIT_STATS`,
works out percentages in host FP arithmetic, which raised the host's
inexact flag while it still held a guest FP operation's flags; the
guest then read FPSCR[XX] set. It now puts the host flags back, as the
`SS_JIT_STATS` report did. A new set of FP chains found it (one case in
20000, run as the 100,000th block was compiled).

**FP records left out with no jump in the AArch64 JIT: tried, not taken**
(`perf/a64-fp-record-skip`, kept local, 2026-12-27). The second of the
three ideas above, measured alone from main. A record that a later one
in the block replaces before anything reads it is a jump over itself;
the change read the code ahead and, where that showed it before the
operation was emitted, left the record out with no code at all, and
compiled a block again with none left out where the guess failed. No
result changes (tests/isa and legs, in both settings, on macOS and on a
Raspberry Pi 5), and the FP runs of `tests/jit/run.sh emit` lose 564
words in 55 blocks, but time is level: SRBench's mandel and the scalar
FP loop within 0.5% of main on Apple silicon (8 and 4 rounds), the Pi's
mandel 0.2% and its scalar loop 0.8% faster (4 and 5 rounds). The jump
over a dead record already costs next to nothing, and the look-ahead and
the second compile would be code kept for smaller blocks alone. The set
of FP chains it brought, made to leave records unread, goes into
tests/isa on its own (`test/isa-fp-chains-dead-records`).

**The FPSCR across the pseudo-kernel's switches**
(`fix/pk-fpscr-sync-at-switch`, 2026-12-26). The pseudo-kernel's sc and
traps may switch contexts, keeping the FPSCR of one and loading
another's whole. They were given it without the bits still pending from
the last FP operation (FR, FI and the exception bits the host had
raised), which then went into the next context's FPSCR; the host FP work
in them could add XX there; and the host kept the last context's rounding
mode. They now take the FPSCR brought up to date and leave with no host
flags pending and the host rounding as the loaded FPSCR says, as
interrupts already did. The `pk-switch` set checks it (Testing).

**glFinish waits** (`fix/gl-finish`, 2026-12-26). glFinish returned at
once, and to the front buffer before the picture was in the window;
OpenGL 1.2.1 (section 5.5) has it return once every earlier command is
done. It now waits for the GPU (`gpu::Wait`), and to the front buffer
puts the picture in first. The part read after one glFinish is read
back in the next one's wait, so a swap or glReadPixels after it meets
the GPU once. A glFinish after a triangle: 70 us on Direct3D 12, 454 on
the Pi 5, where it took none.

## Open faults

Each line gives the fault, then when it was last seen or what covers it.
The detail is in `git show 527f7d1e:PLAN.md`.

- When desktop mode resizes the guest below a camera housing, a window that
  reaches past the shorter height moves up to fit and comes back 1 point
  higher, and the Finder's front window becomes inactive at each switch.
  2026-12-13.
- Guest faults (2026-12-22). With `ignoreillegal false` and `ignoresegv
  false`, boots and the Finder, Graphing Calculator, the QuickTime Player,
  Kid Pix, the Quake III demo and the GL, gamepad and MP test programs met
  no illegal instruction on 9.0.4 or 9.2.2, on the interpreter, the
  AArch64 JIT or dyngen (64-bit and 32-bit Windows; the boot check there
  and on Linux x86-64). Two memory faults were found. On 9.1 to 9.2.2 a
  system task read the I/O chip's timer through a "mac-io" registry node
  we did not have, so at address 0x15038, twice every 120 s: fixed with
  the node. On 9.0.4 one interpreted Kid Pix start in 7 stored through a
  bad free-list link (pc 0x1026d6c0, address 0xeb8c, in guest code that
  the sound component called through `AudioDispatch`, after the QuickTime
  Player had played): the audio interrupt ran Apple's mixer in the
  middle of a call to it, fixed (`fix/audio-interrupt-defer`, above). Since
  2026-12-23 release builds step over both kinds and log them, and
  development builds stop at them (strict mode, above). Not done: a
  program interrupt delivered to the guest (a debugger's trap, mfsr and other supervisor
  instructions in user code); nothing seen needs one.
- Guest faults on macOS x86-64 with the dyngen JIT (found 2026-12-24,
  under Rosetta 2, before the host had run a guest). A vector load made by
  compiled code (lvx) cannot be stepped over on x86 hosts other than
  Linux x86-64, so the emulator ends at one. (Until 2026-12-25 the
  templates there took every guest address from 0x5fffe000 up as one in
  the kernel data page, so a bad access above it went unseen, and the
  code cache and the NewWorld areas above it were read and written as
  that page; they now take the two kernel pages alone, as
  `vm_do_get_real_address` does: `fix/macos-x64-dyngen-kernel-pages`.)
  The interpreter there passes: the handler's
  short cut for those addresses (`safeLoad`, `sigsegv.cpp`) now leaves
  what it does not know to the handler. With the AArch64 JIT a bad
  access counts once for each byte where the helper's access is made
  byte by byte (`vm.hpp`), and its pc is the block's first instruction.
- Mac OS 9.1 to 9.2.2 on macOS x86-64 (under Rosetta 2 only; no Intel
  host has run them). Three faults, fixed on
  `fix/macos-x64-newworld-kernel-page` (2026-12-26):
  - The pseudo-kernel could not start: `pk_unalias_irp` took the kernel
    pages, arrays in the emulator there, for shared memory (`cannot
    detach the second kernel page`).
  - The ROM sat on a 1 MB boundary. A NewWorld ROM's emulator code finds
    its trap table from its own address rounded down to 2 MB, so a ROM
    at an odd megabyte halted the start (3 of 5 starts). Now 4 MB, as on
    a real Mac.
  - With the JIT, BlockMove's lvx and stvx at 0x8f0 went to the host's
    address and not to the low-memory array: each faulted and was
    stepped over, and the copy was lost. Every access the dyngen JIT
    makes without the ops' address macros now tests the address first.
  With all three, 9.2.2 reached the Finder in 15 of 15 starts under
  Rosetta 2 (10 with the JIT, 5 without), with no fault lines. In 4 the
  shut-down never began (the stall below, "Another kind").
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
- At 256 colours the guest's whole gamma ramp is in the colours (as
  upstream), so that depth is brighter than Thousands and Millions, which
  show only what a ramp changes from the start-up one. Displays after the
  first have no gamma. 2026-12-21.
- A boot crash once in about nine (JIT, RAVE, OpenGL, seamless), before
  the hooks went in. 2026-12-10; not seen in 40 boots with other settings.
- A shut-down did not finish, one in three with the JIT on. 2026-12-11; 17
  later shut-downs finished, the last 3 with the JIT on #5 (#15 in it).
- The RAVE CPU rasteriser ran at half speed with the JIT on (22.5 against
  46.7 f/s), seen once, on 2026-12-08, with a MinGW32 build. Not seen on
  current main on 2026-12-26: macOS, Linux x86-64, 64-bit and 32-bit
  Windows, and a 32-bit build with the graphics code back on the x87. On
  each, the JIT is faster and the engine's time per frame is the same with
  it on and off. Not seen on 2026-12-30 either, with that day's code (its
  own binary, and a new build that differs only in time stamps) on the
  same host and desktop, at the same size and with the same demo windows,
  on that day's disk and on another one. In all 7 pairs of runs the JIT was
  as fast or faster. The x87 and SSE state at each call into the engine,
  and the engine's time per call, were the same with the JIT on and off.
  Not reproduced; 2026-12-30.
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
- The standalone Launcher (`MacOSX/Launcher`) does not build: upstream's
  project asks for macOS 10.7, which Xcode refuses, and wraps a Unix build
  that includes `SDL.h` (not SDL 3's) and is named SheepRazor now. 2026-12-25.
- Intel Macs: the 0.3.0 download is universal, and an x86_64 build passes
  the instruction tests under Rosetta and boots 9.0.4 there. No Intel Mac
  has run it. No run on macOS before 27.
- Without the JIT (the default), floating point is slower than in v0.1.0.
  AltiVec Fractal Carbon with AltiVec on gives 133 MFLOPS against 1,448,
  and with it off 190 against 260 (scalar FP). 2026-12-12. Draft #32
  held only the plan and is closed; its branch, altivec-interp-speed,
  is still on GitHub with that one PLAN commit. The fix for vector FP is
  on perf/simd, a branch not pushed yet, held for a rework. 2026-12-25.
- A shut-down did not finish within 90 s in 2 of about 20 benchmark runs.
  Not investigated. 2026-12-12.
- Windows x86-64, 2026-12-21: iTunes plays again with the JIT on (the
  FPSCR record stays lazy under the default deny list). Still open: a
  partial FP deny list runs FP code some 40 times slower.
- Host windows on Windows, 2026-12-22: from the SSH session that started
  a seamless guest the lister finds the emulator's windows, but none is
  visible there (`IsWindowVisible` false, with `debug active on` too), so
  `hostcheck.py` still needs the desktop session.
- Windows x86-64, 2026-12-21: the FPSCR code reads MXCSR itself, not
  through MinGW's fenv (135 ns a call pair): the Quake III timedemo went
  from 68 to 138 fps; a partial FP deny list is 6 times slower, not 40.
- Linux x86-64 and AArch64 (Raspberry Pi 5), 9.2.2, 2026-12-25. The
  read of guest address 0x5000 from the ROM's 68k emulator (pc
  0x504a4dc0), 6 starts in 1,088 on x86-64 and 1 in 37 on the Pi, went
  with the Ethernet driver's fix (Done, "The 9.2.2 start fault"): 0 in
  about 2,000 starts on x86-64 and 0 in 500 on the Pi since. The early
  runaways were the start code's (Done, "Interrupts before the Time
  Manager"); the memory fault 2 s in just below the start of guest RAM
  (pc 0x5046d7cc, the 68k stack run down to it) is taken to be one of
  them, but its own ending was not seen again. Still open, cause not
  found: 1 to 5 shut-downs in 100 on x86-64 never end (more with more
  emulators on the host). `tests/boot` counts them apart, as `KNOWN`.
  - At shut-down Mac OS's Software Update Engine asks its server on
    port 80, then on port 443, which answers its 45 bytes with 7 and
    closes. In a good start the guest closes its side 1.50 s (90 ticks)
    after its own request, however soon the server's close came (300
    starts), and launches the updater.
  - In a stall the guest acks both and never closes, and the Engine stays
    among the current programs, with the guest's clock running, for 10
    minutes and more. The Engine's 1.5 s is its own count of ticks
    (2026-12-27), and in a stall its 85 ms Time Manager task runs some
    1,200 times and is never removed. The 1.5 s task inserted and
    removed again and again is the Finder's, while the shut-down waits.
    The timers run on time and the ticks keep step with the host's clock.
    The guest's TCP has the 7 bytes and the close, and acks them; the
    Engine is not told.
  - Reproduced without the internet (2026-12-27, scratch tools): a
    stand-in server on loopback, with the host date set so that the
    Engine makes its check. A server that never answers stalls every
    start, and the Engine still waits after 300 s. One that answers
    stalls about 2 starts in 100, whatever the gap between the 7 bytes
    and the close, with a reset in place of the close, and when the
    answer comes 20 or 45 s late (1 in 20). The 7 bytes and the close
    reach the guest alike in stalls and good starts (one or two receive
    interrupts, each taken at once), and no pseudo-kernel software
    interrupt is lost. #120 (the idle wait's lost wake-up) did not
    change the rate. With 13 to 17 emulators on the test host's 8 cores it
    stalled 9 starts in 72 (base), and 0 in 68 with `idlewait false` taking
    turns with them in the same runs. Two later runs, with 13 emulators on
    8 cores and the JIT off: base 6 in 78 against `idlewait false` 2 in 78
    (one-sided Fisher p 0.14); base 0 in 44 against `SS_IDLE_BUSY_USEC=0`
    2 in 43 and `SS_IDLE_BUSY_USEC=100000` 1 in 43, no difference. Pooled,
    `idlewait false` stalled 2 of 146 (1.4%) and the base 15 of 194 (7.7%),
    but the base rate varied from run to run, 0 to 12.5%, with the load. So
    the lead is not confirmed: `idlewait false` at most lowers the rate, and
    does not remove the stall, which stays open.
  - Not the cause (on the Intel Linux test host, 2026-12-25): the guest's speed (1 stall
    in 56 starts each with the dyngen JIT, with `jit false` and with
    the guest slowed by 40%); `idlewait` alone (it may lower the rate: above); keys at the close (stalls
    came with no key near it). The Time Manager and the pseudo-kernel's
    waits look normal.
  - The rate fell from 4 or 5 in 100 to 2 when the boot check's
    shut-down poll paused 0.2 s between questions, on a lighter host
    too. It asks with no pause, about 45% of a core for each start it
    watches.
  - With a Process Manager tracer it was 0 in 304 starts, against 3 in
    168 without it (p about 0.045): the tracer may hide it.
  - None in 60 starts without Ethernet. 9.0.4 runs no such check. On
    the Pi it never stalled (0 in 500).
  - Another kind, on macOS x86-64 under Rosetta 2 (2026-12-26): in 4 of
    15 starts of 9.2.2 (3 of 10 with the JIT, 1 of 5 without) the
    shut-down never began. In the one watched with screenshots, none of
    six power keys in 90 s brought up the Shut Down alert, while the
    guest's clock ran and the Finder and Control Strip Extension took
    turns as the current program. In the other starts the alert was up
    within 3 s and the Return taken. Where the key is lost, emulator or
    guest, is not known.
- The 9.2.2 installer stands still at the start of the copy, 2026-12-25
  (macOS, the AArch64 JIT, the retail CD with the driver update
  cleared). It stalled in 15 of 24 runs with the JIT at its defaults,
  and 0 of 19 with `jit false`, `SS_DISABLE_JIT_CHAIN=1`,
  `SS_JIT_DENY=all` or the guest slowed by 40%. Delaying only interrupt
  handling did not clear it (2 of 9 stalled), and the JIT's checker build
  found no block that differed.
  - Mechanism: the installer launches its Engine, sends it the
    open-application event and asks the Process Manager about it. In a
    good run it then sends open-documents. In a stalled one it asks again
    200 times a second, and the answer stays the same for a minute and
    more: the Engine has run for 0 ticks (processActiveTime), though it
    wakes 6 times a second. Up to that first question, both programs'
    Process Manager calls and results match a good run's.
  - Suspected: the installer waits for the Engine to have run for a tick,
    and with the JIT the Engine's start-up and each of its wake-ups end
    inside one tick. Until `fix/pk-active-time` (next), a NewWorld
    install needed `jit false` (or `SS_DISABLE_JIT_CHAIN=1`).
  - `fix/pk-active-time` (2026-12-26): GetProcessInformation answers
    processActiveTime from the host time of each process's turns, at
    least the guest's count (`pm_active.cpp`; `SS_PM_ACTIVE_HOST=0`
    turns it off). In 12 installs of 9.2.1 from the CD, on and off by
    turns with the JIT at its defaults, 6 of 6 with it copied to the
    end and 6 of 6 without stood still at the start of the copy. Not
    run with it: the 9.2.2 updater.
- `dequeue_tm` in `timer.cpp` would loop for good: its walk never moves
  `p` on. It is compiled out (`TM_QUEUE` 0), and the guest sees an empty
  queue. Fix the walk before turning `TM_QUEUE` on. A task that has run
  stays installed until RmvTime, as Apple's does (`tests/timer`,
  2026-12-27).
- Raspberry Pi 5 (V3DV), with Mesa's shader cache cold
  (`MESA_SHADER_CACHE_DISABLE=true`, or a first run): a pipeline of the
  plain, volume or combine fragment shader took 69 to 88 s to make, so a
  program's first draw that needs one (two texture units, for one) stands
  still that long. The same on main, without the pipelines made ahead;
  with the cache warm it takes about a millisecond. The lean and picture
  shaders take 17 and 156 ms. Not looked into: what in those shaders
  V3DV's compiler is slow on. `gltest`, 2026-12-28.

## Next steps

What merged work still needs, then the open pull requests on 2026-12-11
and what each has left.

- Gamepads (#2, merged): the hands-on checklist in #2, then a game that
  asks InputSprocket for needs (the Quake III and Oni demos ask none).
- #5 linux-arm64 (#15 merged in on 2026-12-12): a physical display;
  from #15, AltiVec float NaNs and a run on x86 or Windows (it
  cross-builds for Windows).
- #7 newworld (9.1–9.2.2 to the Finder): the 25 s question mark is now about 2.5 s
  (the search timeout is 1 s). The boot stall at "Starting Up" (about 1 boot in 5 on the
  unfixed base, 2026-12-20) was the Time Manager's timer thread asleep on a stale time after a
  lost abort (timer.cpp, Mach); fixed, 30 + 30 boots with none stalled. Programs, sound input,
  network, seamless mode on 9.x.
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
- #20 tm-crash (`timer.cpp`, `tests/timer`, `tools/timer`): the hands-on
  checklist. The crash that led there is set aside: on 2026-12-11 Mixed
  Mode jumped through a Time Manager task's overwritten transition vector,
  in the application area, and the emulator quit; the task's program is
  not known. 2026-12-22 (`fix/timer-tasks`), fixed, each with a test:
  `PrimeTime(0)` on a stopped extended task; macOS `RmvTime` on a task
  already due; a count of -0x80000000; ticks dropped on the old ROMs while
  the guest was in an interrupt; `TimerExit` leaving the timer thread
  running; the macOS timer thread losing a change of its wake-up time (the
  9.2.2 stall at "Starting Up": it waits in a kqueue now); warnings go to
  standard error. The numbers are in the commit messages. Left: a call on
  9.0.4 comes about 240 us late (30 us under the pseudo-kernel, 330 us on
  Windows); on the old ROMs a tick is still dropped when the guest stays in
  an interrupt over 4 ms; 9.2.2 warns of `RmvTime` for tasks never
  inserted, 3 to 5 times a boot; a count above a day is not cut down to
  it; Linux keeps time on CLOCK_REALTIME.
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
- fix/guest-time-zone-from-host (2026-12-25): each start gives the guest
  the host's time zone and a city in it, in PRAM's location record
  (`main.cpp`, `set_guest_time_zone`, 33 cities). Mac OS 8.6 to 9.2.2
  convert Mac OS Extended dates, which are GMT, by the city at the
  record's place, with its daylight saving, not by gmtDelta; with no place
  they converted by nothing, so Extended dates were off by the host's zone.
  Left: a host zone with no city in the table keeps the guest's place
  (Chatham Islands, Myanmar); Arizona, South Australia and Fiji get a city
  an hour off for part of the year (Denver, Darwin, Wellington); the
  cities were checked in December only. `hostzone false` turns it off.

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
- Saved from the threads research (2026-12-22), not started. Shares are of
  the thread that runs the guest unless said.
  - Windows: `Delay_usec` spins for short waits, so at an idle Finder the
    Tick (6.5%) and Redraw (4.1%) threads use a tenth of a core
    (`timer_windows.cpp`).
  - Windows, dyngen JIT: `block_cache::clear_range` is 6.1% in the iTunes
    visualizer.
  - Pseudo-kernel: `save_cb` and `load_cb` are 12.6% while a window is
    dragged on 9.2.2.
  - Host FP flag calls (fenv) were 4.4% in the visualizer and 7.0% in
    the Quake III demo on Apple silicon. Done on AArch64 hosts
    (2026-12-25): they read FPSR inline and write it only when a flag
    is raised; the Quake III timedemo is 2.2% faster on Apple silicon.
  - OpenGL pictures shown without the read-back ("fix 4"): the read-back
    and the write into the frame are 5 to 9% on Windows and 20 to 35% on
    a Raspberry Pi 5.
  - An OpenGL command queue on a thread of its own: up to 10 to 12% in
    Quake on Apple silicon; weeks of work.
  - Presenting from another thread ("fix 3"): 2% in Quake on Apple
    silicon, 12 ms a second on Windows.
  - Plain guest code gains under 2% from any of this. Its speed has to
    come from the JIT, the interpreter or a second guest CPU.

### Later: suspend and resume (idea, 2026-12-22)

An option to suspend the guest on quit and resume it at the next launch, so
that the app and its windows come back as they were. Not needed for speed:
boot takes under 20 s on good hardware, with few extensions loaded. State to
save: guest RAM, the CPU registers (and AltiVec, FPSCR), the pseudo-kernel's
tables (tasks, waits, timers), the sound and video driver state, the open
disk files. The JIT's code is rebuilt. Guest windows in seamless mode come
back from the guest's own window list. The ROM and disk must be the same
ones, and the disk must not change meanwhile (a shadow file, below, helps).
macOS saving its own window state is refused at start-up
(`disable_window_restoration`): the guest keeps the window state.

### Later: a container for each application (idea, 2026-12-22)

Each guest application in a standalone Mac OS 9 of its own, so that
applications are sandboxed from each other. It needs: a common system image
shared read-only; a temporary shadow file per container (copy on write: the
launch's changes land there and are dropped at quit, or kept); and a host
folder overlaid on the boot volume so that the application and its data
are reachable (the apfsboot prototype, branch newworld-apfs-boot, shows a
host folder as an HFS volume and is a starting point). Open: the shadow
format and block size; HFS and HFS+; how an application is started without
the Finder (a startup item or a launcher); per-container preferences; the
cost of a boot per container (20 s) against resuming a snapshot of a booted
system, which suspend and resume (above) would give. Relates to M6.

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

GPU backend (`SheepRazor/src/gpu/gpu_sdl.cpp`, 2026-12-07): SDL's GPU
API, one render pass per frame into a texture that is read back into
the guest frame buffer. Where no GPU device opens, or with
`RAVE_BACKEND=soft` in the environment, the rasteriser in rave.cpp
draws.

Shaders (2026-12-08): one source, `tools/gpu/shaders/*.hlsl`, compiled
ahead of time by `tools/gpu/mkshaders.py` into the checked-in
`SheepRazor/src/gpu/gpu_shaders.h`. Building the emulator needs no
shader tools; changing a shader needs glslang and spirv-cross (both in
Homebrew).

| GPU API      | Shader form                   | Run on                                               |
|--------------|-------------------------------|------------------------------------------------------|
| Metal        | Metal source, from the SPIR-V | macOS: emulator (Surfaces demo) and gputest          |
| Vulkan       | SPIR-V                        | macOS through MoltenVK (`SDL_GPU_DRIVER=vulkan SDL_VULKAN_LIBRARY=/opt/homebrew/lib/libMoltenVK.dylib`): emulator and gputest. Windows 11 and Linux (x86-64, Raspberry Pi 5), native drivers: gputest and gltest |
| Direct3D 12  | DXIL                          | Windows 11: gputest and gltest. It is SDL's default there |

DXIL needs a `dxc` that signs its output, so it is compiled on the
Windows host (`mkshaders.py --dxc PATH`; scoop's dxc 1.9 is there under
`scoop\apps\dxc\1.9.2609\bin\x64`). Run without `--dxc`, the script
keeps the DXIL the header already has, so after changing a shader it
must be run once with it. `--dxc` can name a script on the Mac that
sends the source to that host and brings the DXIL back: the SPIR-V and
the Metal source then come from the same tools as before (2026-12-22:
the DXIL has both texture units and rq).

`tools/gpu/gputest` builds gpu_sdl.cpp without the emulator, draws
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
| RAVE engine, host rasteriser * | 46.7 f/s, 21 ms; 19.3 f/s, 51 ms     | 22.5 f/s, 44 ms; 11.3 f/s, 76 ms     |
| RAVE engine, Direct3D 12       | 52.7 f/s, 13 ms; 20.7 f/s, 36 ms     | 54.2 f/s, 9 ms; 22.1 f/s, 23 ms      |
| RAVE engine, Vulkan            | 52.9 f/s, 14 ms; 19.9 f/s, 37 ms     | 54.3 f/s, 9 ms; 20.9 f/s, 26 ms      |

(ms is processor time per frame, all threads.) The emulator uses 0.5 to
1 core, as on the Mac. An earlier table here showed 1.5 to 2 cores and
lower rates for some rows: the `fps` command itself was spinning on a
core, because `Delay_usec()` on Windows spins for delays under 2 ms.
It now waits on a high-resolution timer.

With the JIT the GPU backends keep the own renderer's frame rate for a
little over half its processor time; without it they double the rate.
(*) This run showed the host rasteriser at half speed with the JIT on
(22.5 against 46.7 f/s). That was not seen again on 2026-12-26, on
current main, on any host. There the JIT is faster with the rasteriser
too, and the engine's time per frame is the same either way. Nor was it
seen on 2026-12-30, with this run's own binary, host and disk (Open
faults).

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
`SheepRazor/src/opengl/gl_context.cpp` (since 2026-12-21 the `gl_*.cpp`
files there), drawn through `gpu_sdl.cpp`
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
- `tools/gl/gltest` builds `opengl.cpp`, the `gl_*.cpp` files and
  `gpu_sdl.cpp` around a pretend guest (memory, a 640x480 screen, a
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

### NewWorld on this tree (branch newworld, 2026-12-10)

- 2026-12-19, pseudo-kernel wake on signal (branch newworld-pk-wake): `schedule()` polls nothing; the
  emulation thread sleeps until a host interrupt, a timer or the end of a wait. Blue's refused wait is
  answered at once the first time since it last slept, and sleeps when asked again (no 1 ms or 2 s bound).
  MP tasks wake first come, first served. 9.2.2 desktop: 10% of a core against 14%; the poll loop under
  the start-up dialog: 19% against 27%. `tests/newworld/run.sh`, `PK_STATS=1` (AGENTS.md).
  Open: 120 wakes a second remain, from two 60 Hz sources (host tick, the ROM's Time Manager tick task);
  a loop that polls more than 8 objects never sleeps; not built on Linux or Windows.
- 2026-12-19, pseudo-kernel interrupts (branch newworld-pk-interrupts): blue's zero-duration
  polls (MPWaitOnQueue 0x200001, MPWaitOnSemaphore 0x250001 in a ROM loop) spun a host core, now sleep up
  to 1 ms or until an interrupt; host flags are taken over by the PK; MPModify/CauseNotification fire.
  Open: MPCall 58 is undocumented and answered noErr as a guess; the poll bound (1 ms, 10 ms gives
  about 18% CPU against 28%) needs a decision; SWI level bound 1 to 7 is by the 68k IPL range, unverified.
- 2026-12-19, pointer lag on 9.2.2 (window mode, jit false): with the
  button up the pointer's ADB data reached the guest 250 to 680 ms late;
  held down, 5 to 26 ms. Cause: `schedule()` in newworld/pseudo_kernel.cpp
  sleeps through blue's delay, and a host interrupt is taken only when
  the CPU loop runs, so it waited out a WaitNextEvent sleep. Fixed there
  (blue returns when `InterruptFlags` is set); button up now 5 to 14 ms.
  idlewait made no difference. Not yet checked on other ROM builds.
- 2026-12-19, Shut Down and Restart on 9.2.2 (window mode, jit false): Shut Down
  showed "error type 10" and hung; Restart halted with KCall 3 (VMDispatch
  0x13) in the emulator context. The PowerOff trap (0xa05b) was not patched
  on this kernel's path (`patch_68k_pk`, rom_patches.cpp). With it ended by
  EMUL_RETURN as `patch_68k` does, Shut Down exits and Restart boots again.
  The 0x13 call's meaning is not known. Not checked: the exit status, and
  the disk after a Shut Down.
- 2026-12-20, Restart on 9.2.2 (branch newworld-restart-reset): it still
  halted in VMDispatch 0x13. The ROM's restart ends in a jump to its 68k
  reset code and never calls PowerOff. `patch_68k_pk` now ends the routine
  that made the 0x13 calls and puts EMUL_OP_RESET in the reset code: on a
  restart it clears the pseudo-kernel's MP state and pending interrupts
  (`PkGuestReset`) and runs the classic reset list. RAM and the kernel
  records are kept. Checked in window mode only; 9.1 and 9.2.1 not tried.
- 2026-12-20, window sizes (branch newworld-window-sizes): window mode
  offers the standard sizes that fit on the display, and the display's own
  size, in the guest's Monitors panel (`windowsizes`, on by default; off
  restores the old list). Held back from the Display Manager until it has
  saved its start-up pick, as seamless mode holds them: offered at once, it
  picked the largest mode and took a 9.2.2 guest to the display's size about
  40 s after start-up. Checked on copies: starts at 640x480 to 3440x1440
  hold their size and window; picks of 1280x1024 and of the display's size in
  Monitors resize the window. Open: whether a pick survives a restart (not checked;
  the size is held back at start-up, so it should not); the display-size window is 32 points taller than the display's height and runs
  off the bottom.
- 2026-12-20, the drag outline stuck on 9.2.2 (branch newworld-highlight-fix): dragging a folder out of
  a window and back in left the outline on the content area, with rows of 10400 bytes (2600 px at
  millions of colours). The 9.2.2 Finder's save and restore routine (code at 0x1f19cdb8 in RAM, the
  9.0.4 routine's two loads in the other order) takes three values from the row bytes, each in 13 bits:
  the stride, the words in a row and the buffer size. Its word count came out 552 for 2600, so the
  save found nothing and the restore never ran. `patch_finder_row_bytes` now puts all three right, as
  it does the stride on 9.0.4. Checked on copies: 20 of 20 stuck before, 0 of 20 after. Open: the
  owning file of that routine is not identified; 9.0.4's copy of it was not checked for the same words.
- 2026-12-21, nested runs compiled (branch newworld-viz-perf): interrupt handlers and `Execute68k`
  callbacks ran in the plain interpreter at any `execute()` depth above 1; they now use the block
  cache and the JIT (`SS_NESTED_BLOCKS=0` turns that off). And the idle wait at SynchIdleTime is
  skipped when the guest has run for 2 ms since its last idle call (`SS_IDLE_BUSY_USEC`): a program
  that calls WaitNextEvent once a frame no longer waits for the next interrupt each time. iTunes 2
  visualizer on 9.0.4, cap off: 32 to 52 frames a second. Measurements are in the commit messages.
- 2026-12-20, sound on 9.2.2 (branch newworld-awacs-dbdma): 9.1 and later play through Apple's own
  output component ('sdev' awgc), which never calls our 68k one. It drives an AWACS chip and a DBDMA
  channel through its plug-ins (GCAwacsPlugin, DAVAudioPlugin), found from a "davbus" and a "sound"
  node. `newworld/awacs_dbdma.cpp` now is that hardware: registers as plain memory in the mac-io area
  (chip 0xf3014000, DMA out 0xf3008800, in 0xf3008900), an engine thread that polls the channel's
  control register, runs the plug-in's command list at the chip's rate by the host clock and mixes
  the samples into the SDL 3 output, and an interrupt set of our own whose handler the level 1
  interrupt calls. Also needed: `_MemoryDispatch` on the pseudo-kernel (it refused to lock or
  translate RAM at 0x10000000), and "sound-objects" with one output port on the sound node, without
  which the port handler keeps the system volume at 0. Checked on a copy: Output lists Built-in,
  Main Volume and Mute reach the chip, Alerts > Play gives 47104 bytes in 0.27 s and the Speakers
  test 6.29 s of samples in 6.29 s, with no late interrupt and no gap in SDL's output (taken with
  its disk driver); jit true plays too; Restart starts it again. With `nosound true` the nodes are
  left out; 9.0.4 boots as before. The `_MemoryDispatch` patch is on every pseudo-kernel boot. Open:
  sound input; the Output tab says "No settings for this device"; chip register writes under 1 ms
  apart are missed (the port handler's are 10 ms apart); SDL 2 and other audio back ends have no
  host side, so there the nodes are left out; not built on Linux or Windows; the start-up stall
  (4 of 18 boots with sound, 1 of 7 without, the same picture) is no rarer.
- 2026-12-21, frame conversion (newworld-perf-clut-vbl): Thousands and 256 colours through
  `frame_convert.h`, not `SDL_BlitSurface`, and a vector byte swap for Millions; same pixels. No GPU
  palette, VBL unchanged: conversion was under 3% of the emulation thread and no present waits.

Goal: boot Mac OS 9.1 to 9.2.2 from the NewWorld "Mac OS ROM" file,
with a host PseudoKernel (PK) in place of the ROM's NanoKernel, as
SheepStation's New Classic does. Its PseudoKernel is GPL-2.0-or-later,
an independent implementation from traces, Apple's public headers and
XNU's PseudoKernel.c; it asks modified versions to use another name.
We write our own, adapted from it, with credit in COPYRIGHT and README.

**The ROM.** The 9.2.2 file (eMac CD, 4 MB decoded) carries NanoKernel
v02.28. Its ConfigInfo at decoded 0x30d000 tells it apart from the 9.0.4
file: +0x78 = 0x100 (ECB offset), +0x7c = 0x70, +0x80 = 0xe8b0 (emulator
entry), +0x84 = 0xe8c0 (KCall trap table); 9.0.4 has 0xe708/0xe740.
The ROMType string still reads NewWorld. Today PatchROM stops at the
NanoKernel patch (no sr_init match): "Unsupported ROM type".

**Addresses.**

| Item | SheepStation | Here |
|---|---|---|
| Kernel data (KDP) | 0x68ffe000 | same |
| Emulator data (EDP) | 0x68fff000 | same |
| Emulator context block (ECB) | EDP+0x100 | same |
| Second kernel page (InfoRecord, IRP) | 0x5fffe000 | same, unaliased from KDP on POSIX |
| Emulator code | 0x68060000 (an arena copy) | ROMBase+0x460000, the copy PatchROM already makes |
| Dispatch table | 0x68080000 | ROMBase+0x480000 |
| Packed device tree | 0x64000000 | same |
| mac-io latch | 0xf3000000, 512 KB | same, plain RAM |
| ROM high shadow | 0xffc00000, 4 MB | same, a copy of the ROM |

The emulator finds its own code from LR and its table through ConfigInfo
+0xa8/+0xac, so it runs relocated, as upstream already runs the 9.0.4
emulator. A scan of decoded 0x300000-0x400000 for absolute 0x6800xxxx
words and addis/oris immediates finds only ConfigInfo itself (and text),
in both ROMs. Windows' MEM_BULK reservation covers 0..0x60000000, so the
device tree, mac-io latch, ROM shadow and a separate IRP page need another
plan there; deferred.

**Seams in this tree.**

- KCalls: the 17 trap words at EmulatorCode+0xe8c0 (`twi 31,r31,N`)
  become one SheepShaver native op, NATIVE_PK_CALL; the handler decodes
  the slot from pc and sets pc itself. The interpreter, dyngen and the
  A64 JIT all reach it through execute_sheep (the A64 JIT flushes its
  registers first and returns to dispatch).
- `sc`: execute_syscall calls the PK when it is active; sc's decode
  flags end the block, so the decode cache sees the new pc.
- Cold entry: pc = EmulatorCode+0xe8b0, r3 = EDP, r4 = DispatchTable,
  other GPRs 0, instead of jump_to_rom(ROMBase+0x310000).
- Kernel state: the PK writes KDP, ECB, InfoRecord, NanoKernelInfo,
  ProcessorInfo, NKSystemInfo, HWInfo and ProductInfo after InitAll's
  low-memory set-up (which clears 0..0x3000); the stock NewWorld
  KernelData words are skipped.
- Interrupts: HandleInterrupt calls the PK (timers, MP wake-ups, a
  60.15 Hz level-1 post through [KDP+0x67c] and the CR mask
  [KDP+0x674]) and returns before the NanoKernel paths. The ROM's
  level-1 dispatcher at 0xed08 is fronted by a stub that calls
  EMUL_OP_IRQ first.
- No MSR in our CPU core: mfmsr reads 0xf072, which the PK writes into
  context blocks.

**68k ROM patches.** Our patch_68k stops at the first miss. In 9.2.2
these are absent from the whole image: powermac_id, nvram2-7, timek,
page_size, page_size2, gc_mask, cpu_speed, time_via, open_firmware.
Many others match only outside their stock windows (reset 0xba,
univ_info 0xe198, via_init 0xaad8, cuda_init 0x9be2, tm_task 0x10586,
via_int2 0xbbc8, via_int3 0xec50/0xed08 and more). SheepStation's
New Classic patches wherever its whole-image search lands, skips misses,
and has its own choices: the authentic UniversalInfo and AddrMap, no
name_reg patch (the classic NameRegistry HLE hangs in FindLibSymbol
there), the ROM's own driver installer (video comes from the device
tree's ndrv), host Time Manager stubs written into the ROM's trap-table
image, Egret through EMUL_OP_POWEROFF, Cuda power-off and PRAM stubs.
So PK mode gets its own patch list here, site by site, rather than
loosening the stock one.

**Device tree.** The ROM reads a packed tree ("PMR&BGsTree") from
HWInfo+4. The PK builds it: root (PowerMac3,1), mac-io (Keylargo) with
via-cuda and disk, chosen (bootpath), options, aliases, openprom, video
(our video ndrv), and the ROM's own Parcel properties (prcl entries,
LZSS) matched by compatible name. DecodeROM keeps the parcels for this.

**Order of work.** 1) seams, detection and PatchROM gating, then a
9.0.4 regression; 2) kernel state, cold entry, KCall and sc handlers;
3) device tree and video; 4) the boot disk; 5) JIT; 6) sound and the
test programs.

**Progress (2026-12-10).** Each step below was run on a fresh `cp -c`
of macos922-apps.img with the eMac 9.2.2 ROM file, `jit false`, and
`PK_LOG=FILE`, which traces every KCall and sc, plus, once a second,
the guest pc and the 68k registers (d0-d7 = r8-r15, a0-a6 = r16-r22,
a7 = r1, 68k pc = r24). After each step 9.0.4 still booted to the
Finder, with jit false and with jit true, on a fresh copy of
disk-clean-904.hfv.

1. Seams, the PK and a short patch list (reset, UniversalInfo, AddrMap,
   RunDiags): the first ReturnFromException resumes the emulator; the
   68k code then stops in `moveq #$30,d7; bra.s *` at ROM+0x9754, the
   timeout of a Cuda handshake that polls the VIA shift register
   (btst #2,$1a00(a1)). Our mac-io area is plain RAM, so it never
   answers. SheepStation answers with VIA and Cuda models; we patch
   the hardware set-up out instead, as the stock list does.
2. via_init, via_init2, via_init3 and cuda_init, from the stock list
   with wider windows (the 9.2.2 sites are 0xaad8, 0x9584, 0x9630,
   0x9be2): the boot then walks a heap block chain forever
   (ROM+0x365d2..0x3666a, a0 = 0x2800). That is the system zone at its
   default place, 0x2800, which our XLM low memory overlaps.
   nvram1 is left out: in these ROMs its pattern (0x75d0) is a SANE
   routine, as SheepStation found.
3. The 60 Hz tick thread checked XLM_IRQ_NEST, which 9.2.2 code now
   overwrites; with the PK active it always signals, and the PK decides.
4. mem_top, sys_zone and boot_stack (stock windows, same code): the zone
   moves to RAMBase (0x10000000 on this host) and the boot gets to
   _EgretDispatch ($A092), whose Cuda byte exchange (ROM+0x9800..0x9866)
   waits on the VIA forever.
5. The Egret veneer (`move.l ([$2010],$18),-(sp)`, at 0x98ac in 9.2.2)
   answers noErr, as in the stock list (power-off still to do): the boot
   runs VMDispatch 0x0a, RunAlternateContext into native code and back
   three times, and reaches the first MP service call: `sc 63`
   (r3 0x00050001) from 0x500cf0e8, in the alternate context. The PK
   halts there; the MP calls are next.
6. An MP core in the PK: one CPU; blue (the 68k emulator's task) never
   blocks, and a wait it cannot meet returns kMPBlueBlockingErr; other
   tasks are cooperative coroutines run round robin when blue idles or
   waits; queues, semaphores, critical regions, event groups, timers
   and notifications; software interrupts go through ECB+0xd0 and the
   EDP level table. Durations: 0x7fffffff is forever, > 0 ms, < 0 -µs.
   The boot then stops in SysError 12 (unimplemented trap) at `_InsTime`.
7. These ROMs have no 68k Time Manager: the trap-table image leaves
   InsTime, RmvTime, PrimeTime and Microseconds for a native one
   installed later, but Enable60HzInts calls InsTime first. PK mode
   writes the stock EMUL_OP stubs into free ROM space (0x2fd240) and
   points the image's four entries at them, as SheepStation does. Next
   stop: SysError 25.
8. SysError 25 came from the native MESH SCSI SIM: its DMA set-up calls
   GetPhysical, which fails for any logical address above the logical
   RAM size, and our RAM sits at logical 0x10000000. The stock fake
   SCSI Manager patches (DISABLE_SCSI) are now in the PK list too, with
   wider windows. Real GetPhysical answers are still to do, for drivers
   that need them. Next stop: the boot spins at 0x500ca5d0 in .BCScreen,
   which sends an I2C request through _EgretDispatch and waits for its
   completion routine to run.
9. The PK Egret stub now sets pbResult and calls pbCompletion, as the
   real Egret Manager does at 0x905e. Next stop, within the first
   second: a 68k address error (vector 3; DSErrCode 2) with pc
   0x49610063, then the SysError hang (`bra.s *` at 0x500047ae, no
   DSAlertTab yet). A temporary hook on the vector stub at 0x49b2
   showed the frame: SR 0x2700, PC 0x49610063, format B; on the stack
   below it, 0x49610060, 0x49610063 and a return into the Memory
   Manager at 0x500370ac. The last PK events before it are `sc -1`
   calls from Memory Manager glue and a KCall 0 (RunAlternateContext)
   from 0x500ed3f4. So something jumps to a bad proc pointer, or a heap
   block is corrupt; not yet known which. 9.0.4 still boots to the
   Finder with jit false and true.
10. The address error came from the Egret stub itself. It ran the
    completion of special packets (cmdType $FF) at once, and those
    install a handler: the ADB Manager's, called with d0 its own
    address as the length, copied 0x6f18 bytes into a 12-byte stack
    buffer. The stub now leaves special packets alone and answers ADB
    packets with no reply (byteCnt 0). The ADB Manager then found no
    device and called `_PowerDispatch`, unimplemented (SysError 12), so
    `_ADBOp` is replaced and ADBInit's wait taken out, as in the stock
    list. Next, blue hung in the native `_Delay` (a DelayFor wrapper
    around MPDelayUntilSys): Ticks stayed 0, since nothing posted an
    interrupt. The PK now posts our host interrupts as level 1, as the
    NanoKernel does: level 1 in the emulator's IPL word (pointed to by
    KDP+0x67c) and PostIntMask (KDP+0x674) in its CR. The stock
    via_int/60 Hz patches, plus a jump from the CHRP level 1 entries
    (two copies; 0xed08 is live in 9.2.2), take it to EMUL_OP_IRQ.
    Ticks now run. Next stop, about a second later: SysError 0x3f2.
    Native code calls its SysError glue (0x500fb96c, `sc -1` to the
    68k `_SysError`) from a fatal-error reporter at 0x500ed6a4, which
    maps internal codes 1000-1004 to 0x3f2/0x3f3. Its callers are five
    error exits at 0x500ef73c-0x500ef770, in the native-to-68k
    switching glue (the code around the KCall 0 from 0x500ef238), taken
    when one of two helper calls (TOC -0xec, -0xf0) fails. The last PK
    events before it: KCall 1 (RunAlternateContext) refused while an
    interrupt was pending (CR & r4 = TestIntMask), which the real
    NanoKernel handles in its pending path at 0x50312cb0. Suspect our
    refusal leaves the emulator in a state the glue does not expect.
    9.0.4 still boots to the Finder with jit false and true.
11. 9.1 and 9.2.1, each booted from its install CD onto a blank 1 GB
    HFS disk (`bootdriver -62`, jit false). Both now stop where 9.2.2
    does, so the SysError 0x3f2 is common to the whole line.

    | Release | Media | "Mac OS ROM" | NanoKernel |
    |---|---|---|---|
    | 9.1 | Mac OS 9.1 Install CD (691-2746-A).dmg | 2,448,456 bytes, parcels | v02.21, info 0x140 bytes |
    | 9.2.1 | macos921.iso; MacOS921_Internal.iso holds the same ROM file | 2,552,508 bytes, parcels | v02.24, info 0x160 bytes |
    | 9.2.2 | the 9.2.2 test images (an eMac ROM) | 2,782,462 bytes, parcels | v02.28, info 0x160 bytes |

    - The 9.1 .dmg is a raw CD image with 2352-byte MODE1 sectors; it
      has to be cut to 2048-byte sectors before the emulator can use
      it. Its ROM's boot script says `lzss-offset`, but the data there
      is a parcels image. The `Apple Mac OS 9.2.1.7z` archive was not
      unpacked, as the two 9.2.1 ISOs already give the ROM. No plain
      9.2 media has turned up.
    - All three ROMs match the PK's ConfigInfo detector. The PK now
      reads the NanoKernel version from the ROM (`li r12,v; sth
      r12,0xfe4(r1)`) and reports it in the NanoKernel info record.
    - What 9.1 and 9.2.1 needed: the Cuda send and PRAM routines are
      found by search (0x9bfa/0x76bc in 9.2.2, 0x9b2a/0x75fc in 9.2.1,
      0xa85a/0x80c0 in 9.1); 9.1's RunDiags call sits right before the
      pattern rather than 8 bytes before, and its MemTop fix at 0x11a;
      9.1's KCall trap table has 16 twi slots, not 17; and ConfigInfo
      +0xb0 gives the start of a list of (address, value) pairs for
      low memory, at +0xff4 in 9.2.x (only the 68k reset pc) and at
      +0xfd4 in 9.1 (reset pc, then 0xc20, 0x104, 0x824 and 0x1d4).
      The PK writes the whole list. 9.1 also makes MP call 11 (is task
      r3 the blue task), which the PK now answers as the NanoKernel
      does.
    - 9.1: the 68k `_SysError` spin at 0x50004850, d0 = 0x3f2. Last PK
      events: alternating KCall 0/1 around `sc -1` calls from
      0x50114c84 and 0x501154fc, then `sc -1 lr 50106c58 r3 50004a80`
      (the SysError glue) and `kcall 0 lr 500fa728 r3 000000ff r4
      00001002 ctx alt`.
    - 9.2.1: the spin at 0x500046f0, d0 = 0x3f2. Last events: the same
      pattern with `sc -1` from 0x50109184 and 0x501099fc, then `sc -1
      lr 500fb114 r3 50004920` and `kcall 0 lr 500eea78 r3 000000ff r4
      00001002 ctx alt`.
    - 9.2.2 unchanged: spin at 0x500047b0, last `sc -1 lr 500fb988 r3
      500049e0`, `kcall 0 lr 500ef238 ... r4 00001002 ctx alt`.

    9.0.4 still boots to the Finder with jit false and true.
12. The SysError 0x3f2, found and fixed; 9.2.2 now runs on to a black
    screen (2026-12-10, jit false).
    - Cause: DriverServicesLib's initialisation (the PEF container at
      ROM 0x182fa0 in 9.2.2) returned -108. CFM turned that into -2821
      (cfragInitFunctionErr), the boot into internal error 1003, and
      that into SysError 0x3f2. DSL's CurrentExecutionLevel returns 6
      (hardware interrupt) whenever the interrupt nesting count at
      ExpandMem+0x31c is nonzero, and DSL's allocator refuses to work
      at any level but task level.
    - The count was negative. Each CHRP level entry (`movem.l
      d0-d3/a0-a3,-(sp); moveq #N,d3; bra`, six per vector set) goes on
      to `addq.l #1,([$2b6].w,$31c)`. The VIA handler returns through
      the common CHRP exit, which takes one off. Our level 1 patch
      jumped from the entry straight to the VIA handler, which skipped
      the increment but kept the decrement.
    - Fix: the entries now jump to a stub at ROM 0x2fd2a0 that does the
      increment and then jumps to the VIA handler. Watched over testctl,
      the count stays at 0 through the boot.
    - 9.2.2 then reached SysError 12 (unimplemented trap): `moveq #$22,d0;
      _PowerDispatch` at 0x500022f2 (PMgrStateQInstall). The ROM's trap
      table image leaves $A09F empty, like the Time Manager traps, for a
      native Power Manager that is not loaded here. A stub at 0x2fd2c0
      now answers 0 (noErr, no features) to every selector.
    - 9.2.2 now runs on: no SysError after 40 s, a black screen, the 68k
      pc moving. The PK log grows by about 8 MB a second with KCall 0/1
      pairs around `sc -1` calls into 68k code at 0x50033726,
      0x500336fe and 0x50044ff0 (16383 each in the last 200,000
      lines) and 0x5002c382, 0x500337e4 and 0x50033806 (8192 each).
      This is a loop, or a long wait, still to identify. The display
      driver may not be up yet.
      Without PK_LOG it is the same: after 100 s, a black screen, no
      SysError, Ticks at 0x2e9c and rising.
    - 9.1 and 9.2.1 no longer reach the 0x3f2 either, but they now stop
      at another SysError, after fewer PK events than before (9.1: 818
      KCall and `sc` lines against 1257; 9.2.1: 987 against 1411).
      Whether that is a new fault further on or a regression from the
      level 1 stub is not settled. The count stayed at 0 on 9.1, but
      only through Ticks 0 to 2. 9.1's ROM has two increment sites, not
      three, so the stub's assumptions are checked on 9.2.2 only. Their
      runs boot an install CD onto a blank disk, while 9.2.2 boots an
      installed disk, so the CD path may also differ.
      - 9.1: spin at 0x50004850, d0 = 3 (illegal instruction) with the
        `_PowerDispatch` stub, d0 = 2 (address error) without it, one
        run each. The PK log follows the old run until about line 750
        of 970, then takes another path (`sc -1 lr 50114f40 r3
        50034f46`).
      - 9.2.1: spin at 0x500046f0, d0 = 2, a7 17ffe782. The long at a7,
        0x50004974, is 0xc0 below the one at a7 in 9.2.2's SysError 12
        (0x50004a34), as the spin addresses are, so it is probably the
        SysError routine's own return address. The faulting pc is not
        known yet.
      - Next: re-key the 68k ring on 0x50004850 and 0x500046f0, and
        bisect the level 1 stub on these two releases.

    9.0.4 still boots to the Finder with jit false and true after this
    change.

13. 9.2.2 reaches the "Mac OS 9.2 / Starting Up…" screen on our video
    driver and starts loading extensions, then stops at an address
    error (2026-12-10, jit false).
    - Where the black screen waited: the 68k ring, keyed on the
      SysError routine's mouse wait (0x50004d5e), showed the boot
      looking for a startup disk. patch_68k_pk installed none of our
      drivers. They now go into free ROM space at 0x2fb000 (no DRVR 4
      to replace in these ROMs). EMUL_OP_INSTALL_DRIVERS runs through a
      stub at 0x2fd2d0, just before the routine after the unit table
      set-up (0x9c4 in 9.2.2), which still opens .Sound, .EDisk and
      the other ROM drivers. The driver copy is now `copy_drivers()`,
      shared with patch_68k.
    - SysError 10 (line F) next: the System's 'boot' 3 called through
      the vector table at $205c, which no NewWorld ROM installs (it is
      ffffffff on 9.0.4 at the Finder too). rsrc_patches.cpp's patch 8
      branches over that call for NewWorld ROMs, but resource patches
      need the vCheckLoad hook, which patch_68k_pk did not install. It
      does now. The site is below the stock search window: 0x66328 in
      9.2.2, 0x661c8 in 9.2.1, 0x6b808 in 9.1 (0x7a148 in 9.0.4).
    - SysError 102 (dsOldSystem) next, from 'boot' 3's machine check.
      It reads "compatible" from Devices:device-tree in the Name
      Registry and looks for it in the System's 'btbl' list (MacRISC,
      iMac,1, PowerMac1,1, PowerMac2,1, PowerMac3,1, …); only a
      System whose 'vers' 1 stage is alpha or earlier skips the check.
      patch_68k_pk had not installed EMUL_OP_NAME_REGISTRY either, so
      there was no device tree at all, and so no video node: no display
      driver was ever opened and VIDEO_LOG stayed empty. The patch is
      now installed (0x2fa in 9.2.2 and 9.2.1, 0x2e8 in 9.1, below the
      stock window), and on pseudo-kernel ROMs only the device tree
      gets "compatible" = PowerMac1,1, MacRISC, Power Macintosh (a Blue
      and White G3, which every 9.x release supports).
    - With that, the "Starting Up…" screen draws, through our video
      driver, and VIDEO_LOG shows the usual opens and controls. Ticks
      then froze at about 0x730 with the CPU at 100%. A native ring
      showed the USB expert (the ROM's PEF container at 0x1e8a90,
      INIT_USBExpert) polling TickCount in an alternate context. The
      pseudo-kernel only posted interrupts to the emulator's CR, which
      it never sees while an alternate context runs.
    - The NanoKernel ends a running alternate context when an interrupt
      is posted that the context's CR mask (RunAlternateContext's r4,
      0x00200000) covers. The emulator code after the RunAlternateContext
      call shows how: with exception code 0 in the context block and the
      posted bit in its CR, it backs the 68k pc up over the mixed-mode
      instruction, takes the interrupt, and runs the context again from
      its saved state. The pseudo-kernel now does this (`preempt_alt`).
    - 9.2.2 then runs on: Ticks rise, the first extension icon draws,
      and after about 90 s an "address error" alert (DSErrCode 2) is up.
      That is the same code at which 9.1 and 9.2.1 stop, but 9.2.2 gets
      there much later, during extension loading. Next: key the ring on
      the address error and find the faulting code.
    - 9.1 and 9.2.1 (install CDs) are unchanged by all this: SysError 2
      with Ticks at 2 to 4, before the System is read. Item 12's next
      step stands.
    - 9.0.4 still boots to the Finder with jit false and true.
14. 9.2.2 (jit false) now gets through extension loading to the desktop:
    menu bar, clock and desktop pattern, with the watch cursor. The
    Finder does not appear in 4 minutes, and the clock stops.
    - **The address error was _SleepQInstall** ($A08A, selector in bits
      9 and 10 of the trap word). The dispatcher (0xd4e0 in the 9.2.2
      ROM) goes through the Power Manager's globals at PMgrBase ($0D18).
      - In 9.0.4 the ROM's classic init sets them (0x10024fe0). It
        tests hwCbPwrMgr in HWCfgFlags; with the bit clear it sets
        $A085, $A09E, $A09F and $A08A to Unimplemented instead.
      - The 9.2.2 boot clears PMgrBase at 0x28c. At 0x29e it loads
        NativePowerMgrLib (GetSharedLibrary, 'pwpc') and calls its
        PMInitialize. On any error it skips this without a word, which
        is what happens here.
      - The classic routine is still in the ROM (0xc3c0), but nothing
        calls it.
      - So PMgrBase stays 0, and the first extension to install a
        sleep queue entry (a 10-byte SleepQRec) jumps through low
        memory.
      - NativePowerMgrLib comes from the ROM file's "CodeRegister Node
        Parcel". Its siblings there are AGPLib, EtherPrintfLib and
        StartLib. The "CodePrepare Node Parcel" carries TimeManagerLib,
        NVRAMServicesLib and RTCServicesLib.
      - The library imports ThePluginDispatchTable from PowerMgrPlugin.
        That is the via-cuda node's 'pef,AAPL,MacOS,PowerPC,register'
        ndrv.
      - The ROM's 68k code registers these libraries from device-tree
        nodes that carry the parcels' properties. Our name registry
        builds none of those nodes.
      - For now rom_patches.cpp points $A08A at the _PowerDispatch stub
        (moveq #0,d0; rts), but only when the trap image holds that
        dispatcher. Sleep requests succeed and nothing is queued.
    - **A native runaway came next, and it was an upstream kpx_cpu
      bug.**
      - Native code in a just-loaded fragment returned to 0x1044656c.
        That address is the first word of the Pascal string
        "\pDelayedEventsLib" on the stack.
      - The decode cache's block at 0x10cbe764 still held the code of
        an earlier fragment at that address: an epilogue (lwz r0,0x58(r1);
        addi r1,r1,0x50; …; blr).
      - The CFM had flushed the new code with icbi over
        0x10caebc0–0x10ccf340. `block_cache::clear_range` walks only the
        hash lines from start to end when `cacheline(start) <
        cacheline(end - 1)`. The hash has 0x8000 lines of 4 bytes, so a
        range over 128 KB wraps, and its end line can still land above
        its start line. Here it walked lines 0x3af0–0x3ccf and missed
        line 0x79d9.
      - `clear_range` now takes that path only for ranges under 128 KB.
        Larger ranges scan the active list.
      - This affects every interpreter run, 9.0.4 included. The JIT
        keeps its own tables.
      - An upstream candidate, not sent.
      - A smaller gap remains: a block that starts before a flushed
        range and ends inside it hashes outside the walked lines.
    - **AppleShare then stopped with "unimplemented trap".**
      - AppleShare reads the word at UnivInfoPtr ($0DD8) + 0x10 and
        tests bit 8 (hwCbPwrMgr, the old Power Manager). The bit is
        clear, and HWCfgFlags ($0B22) is 0x6800 at run time.
      - With the bit clear, AppleShare calls _PowerMgrDispatch ($A09E)
        selector 1, PMFeatures. This is the 68k at 0x10d5b0e4–0x10d5b0f8
        and the ring, in which the beq is taken. The trap image leaves
        that trap empty as well.
      - $A09E now shares the _PowerDispatch stub.
      - $A085 (_PMgrOp) is still empty, and no caller has shown up.
    - **The right fix for all three Power Manager traps** is to load
      NativePowerMgrLib as the real boot does. That needs the
      CodePrepare and CodeRegister nodes, and a via-cuda node with
      PowerMgrPlugin, in our device tree. That plugin will want Cuda
      power commands.
    - **Next:** find where the Finder launch waits. The PK tick log or a
      68k ring will show it.
      - The stopped clock only shows that nothing in the foreground
        handles events. Interrupts stopping is a guess.
      - The first check is to peek Ticks ($016A) twice at the stall. If
        it still rises, the launch waits on something else. If it is
        frozen, look at `preempt_alt` and how interrupts are delivered.
      - With jit true, 9.2.2 reaches the same desktop, sooner. There
        Ticks stayed at 0x0ed6 over 5 s: it is frozen, so interrupt
        delivery is the lead. This was not yet measured with jit false.
    - **9.1 and 9.2.1 now boot to the Finder** from their install CDs
      (jit false, 45 s). The CD window is open, Macintosh HD is mounted
      and the menu bar is the Finder's. Their early SysError 2 (items 12
      and 13) went away with the block cache fix, so it was most likely
      the same stale code.
    - 9.0.4 still boots to the Finder with jit false and true, on a
      fresh copy of the clean disk.
15. **9.2.2 boots to the Finder, with jit false and jit true** (2026-12-10,
    macos922-apps.img, fresh copy; about 90 s with jit true, under 120 s
    with jit false).
    - **Ticks was frozen with jit false too** (0x0c87 over 5 s, 170 s
      after boot). Each once-a-second PK tick line showed the same place:
      - the emulator at 0x5046e1a0, right after its RunAlternateContext
        KCall, with 68k pc on a mixed-mode return frame ($FE02) on the
        stack;
      - a native alternate context preempted at 0x10f5d42c, about 60
        times a second at the stall (46 a second over the whole run).
    - **The interrupts were posted but never taken.** A temporary count
      in EMUL_OP_IRQ stopped at 3000 while InterruptFlags stayed set and
      the IPL value stayed 1. r25, the emulator's status word, read 0x807
      at the stall and 0 or 0x800 before it: its low three bits are the
      68k interrupt mask, 7 here. So 68k code at mask 7 had called native
      code that never returned, and the emulator rightly re-ran the
      context after each preemption.
    - **The native loop** walks a queue whose head is the first long at
      [TimeVars] ($0B30), removing every task whose record or routine
      (+6, tmAddr) lies in a range of code being unloaded. It ends only on
      a nil link. TimeVars was 0xFFFFFFFF, so it read through -1 forever.
    - **Nothing sets TimeVars under the pseudo-kernel.** The Time Manager
      is ours, on the host (timer.cpp), since these ROMs have no 68k one
      (item 7 and patch_68k_pk). 9.1's install CD has -1 there too and
      boots, so its boot never unloads such code. Under 9.0.4, TimeVars
      points to a system heap block whose queue head is 0: timer.cpp keeps
      the tasks and the guest sees an empty queue (its TM_QUEUE code is
      off, and its `dequeue_tm` would loop, as `p` never advances).
      Presumably the native TimeManagerLib, a CodePrepare parcel we do not
      load, sets it on real machines; not checked.
    - **Fix:** under the pseudo-kernel, each InsTime sets TimeVars to
      XLM_TIME_VARS (0x2900, 0x20 bytes, zeroed) if it does not point
      into RAM. The walker then finds an empty queue, as under 9.0.4.
      - Tasks of unloaded code still stay in timer.cpp's queue, as under
        9.0.4.
      - What was being unloaded at the desktop is not known.
    - **Results:**
      - 9.2.2, jit false: the Finder at 120 s. Menu bar with Finder
        menus, desktop icons and the Control Strip. Ticks rose 0xb7 in
        3 s, OP_IRQ kept counting, and the ExpandMem +0x31c count varied
        from 0 to 4 across samples.
      - 9.2.2, jit true: the same Finder at 90 s; Ticks rose 0x10a
        between two samples whose interval was not timed.
      - 9.0.4: the Finder with jit false and true, on a fresh copy of the
        clean disk.
    - Not done: the test apps on 9.2.2, and 9.1 and 9.2.1 with jit true.
16. **Crash reports from these runs, and the fault handler's ranges**
    (2026-12-10). Ten crash reports from 2026-12-10 came from this
    branch's 9.2.2 runs. Each was matched to its run by launch and capture
    time (the report's `procLaunch` and `captureTime`) and by that run's
    standard error.
    - **Six reports, pids 35466, 35910, 36480 and 37369 (18:33–18:39) and
      40341 and 40590 (21:15–21:16): runs d3 to d8.**
      - The guest jumped to an unmapped pc, with r1 = 0, after running
        stale decoded code: 0xfed61000 five times and 0x4000 once.
        sigsegv_handler rightly found that fatal and printed its dump.
      - `dump_disassembly` then read the same pc and faulted again inside
        the handler. The report says "exc handler", with memmove on top.
      - Both faults are gone:
        - the jumps stopped with 23d58a13 (stale decoded blocks over
          invalidated ranges), and no run since has had one;
        - 46507c55, from the JIT work, makes the dump print "unmapped"
          instead of faulting.
    - **Four reports, pids 45930, 48760, 50066 and 51219 (21:27–21:53):
      runs f1 and g1 to g3, item 15's stall.**
      - The handler did not refuse a fault here: standard error has no
        SIGSEGV dump. The reports give the termination as "Terminated:
        15, by pkill": I stopped each run while its main thread was inside
        a guest fault.
      - The walker of item 15 loads 4 bytes at guest 0xFFFFFFFF. That load
        crosses the end of the 4 GB guest window: host 0x400100000000,
        right after the ROM copy at 0xffc00000, is not mapped.
      - The walker faulted on every pass, and each fault was skipped (pc
        in RAM, ignoresegv). A SIGTERM that arrives while such a Mach
        exception is pending leaves the system to report the pending
        EXC_BAD_ACCESS as a crash.
      - 8e94bade ends the stream of faults, and with it these reports. The
        runs after it (g4, j2, r1, s1) left none.
      - Any guest stuck in a faulting loop will do the same when killed.
    - **None of the ten came from code outside mac_fault's ranges.**
    - **Where NewWorld guests run code.** A temporary check in the
      interpreter's block decoder logged each 4 KB page holding the start
      of a new block outside ROMBase..+ROM_AREA_SIZE, RAM and the DR
      cache.
      - Over 9.2.2 to the Finder and 9.1's CD to the Finder, both with jit
        false, it logged one page: 0x5058f000, with pc 0x5058fe48 called
        from ROM at lr 0x500e11c4.
      - That page is SheepMem (ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE
        onwards), where upstream's resource-manager thunks (thunks.cpp)
        live. Every guest runs them.
      - Under the pseudo-kernel, the NanoKernel's areas hold only data:
        KDP 0x68ffe000, the InfoRecord page 0x5fffe000 and the ROM copy
        at 0xffc00000. The emulator code runs from ROMBase+0x460000,
        inside the ROM area.
      - So mac_fault needs no NewWorld range, and is unchanged. A fault
        inside a SheepMem thunk is still fatal with the interpreter (the
        JIT build counts SheepMem already), as upstream has it.
        0x74000030 did not appear in these runs.
    - The scratch run scripts now record each emulator's pid and set
      SEAMLESS_LOG.
17. **Ticks, the ROM's 60 Hz Time Manager task, and interrupts at the
    9.2.2 Finder** (2026-12-10).
    - **Ticks rose twice as fast during boot.** With jit false, OP_IRQ ran
      about 60 times a second, and Ticks ($016A) rose 118 to 120 times a
      second.
    - **Why.** These ROMs run the 60 Hz handler (the Ticks increment, VBL
      tasks and the cursor) from a Time Manager task when $0DD4 bit 6 is
      set, as it is here ($0DD4 = c3 01 bf 06). Otherwise they run it from
      the VIA's 60 Hz interrupt.
      - The task is the 16 bytes just before the handler that EMUL_OP_IRQ
        patches: it primes itself again for -16626 (16626 us) through
        `jsr ($0568)` and branches into the handler at its Ticks increment.
      - It is at 0xbbb8 in 9.2.2's ROM. The same code is at 0x117f8 in
        the 9.0.4 machines' ROM, where the bit is clear.
      - EMUL_OP_IRQ also runs the handler, from our host tick (d0 = 1), so
        it ran twice.
    - **Fix.** PkPatchROM finds the task by its bytes and keeps its
      address. OP_PRIMETIME notes each time that task primes itself.
      While it has primed itself within the last second, EMUL_OP_IRQ
      returns d0 = 0, and the patched handler's `beq` skips to the `rts`
      in front of it. If the task stops, the host tick takes the handler
      back after a second. Both hooks are behind PkActive(), so 9.0.4 is
      unchanged.
    - **Result** (9.2.2, jit false, a fresh clone each run). Ticks against
      host time over 10 s windows. Taken with the host's load average
      between 9 and 16, so these are not timings (n=2):

      | Run | +15 s | +25 s | +35 s | +120 to +141 s (Finder) |
      |---|---|---|---|---|
      | p1 | 60.1 | 60.2 | 59.4 | 56.8, 69.8, 69.6 |
      | k1 | 54.2 | 119.6 | 60.2 | not measured |

      - In p1 a temporary print showed OP_PRIMETIME seeing the task (its
        TMTask at 0x1002b720, tmAddr ROMBase+0xbbb8) prime itself all
        through boot, past the 3000th PrimeTime call.
      - k1's second window still counted twice. A guess, not checked:
        the task went more than a second without priming itself, under
        load, and the host tick took the handler back while the task's
        late firings caught up.
      - k1 quit before its later windows. Its binary was rebuilt while it
        ran, so that exit is not counted below.
      - At the Finder Ticks rise 48 to 75 a second in 5 and 10 s windows (p1
        and the gate below), as before the fix: the Time Manager's catch-up,
        below.
    - **At the Finder, Ticks rise about 60 a second, but level 1 runs only
      about 4.5 times a second.** Measured with temporary counters, with
      the host's load average between 43 and 63, so the rates are rough
      (n=2).
      - After about 31 s, OP_IRQ's VIA branch ran about 4.5 times a second
        (600 calls in 74 to 160 s). Ticks rose 64 to 67 a second.
      - The Time Manager keeps Ticks up. TimerInterrupt runs only from
        OP_IRQ, and fires a late task once per call. The 60 Hz task primes
        itself relative to its last wake-up, so it stays due and fires
        again on the next calls, catching up in bursts.
      - The guest's interrupt mask, sampled on each host tick: 0 for 10
        to 17% of samples, 1 for 26 to 40%, 7 for 28 to 40%. So the 68k
        runs with level 1 masked about 80% of the time, and the level 1
        interrupt waits.
      - Alternate (native) contexts were running in 8 to 27% of the
        samples.
      - The level 1 chain itself is whole: $64 → the 'Lvl1' patch → our
        LEVEL1_PATCH_SPACE stub → the VIA handler → $196 = EMUL_OP_IRQ.
        Every level 1 interrupt that is taken reaches OP_IRQ.
      - Which code runs at masks 1 and 7 is not known yet. ADB, the
        cursor and VBL tasks run at the lower rate. The Finder still
        works.
    - **Guests stop by themselves.** Two 9.2.2 runs with jit false (s1,
      t1) quit about 7 and 2 minutes after launch, and a 9.1 CD run with
      jit true (j1) about 2 minutes after launch, before its first
      screenshot, so whether it reached the Finder is not known. None left
      a crash report or a fault.
      - In the 9.1 run, the emulator's execute loop returned with a
        pointer on the 68k stack to the System's alert text saying that
        main power is lost, the machine runs on its UPS, and it will soon
        go into a low power state.
      - Presumably the System's power monitor reads battery or UPS state
        from the Power Manager, gets our stub's answers, decides it is on
        reserve power, and shuts down. Not checked: which call it makes.
      - Not every run stops: 9.2.1's CD with jit true ran 423 s and was
        still at the Finder, and p1 above was still running at 141 s.
      - The fix is the one in item 14: load NativePowerMgrLib, which
        needs the CodePrepare and CodeRegister nodes and a via-cuda node
        with PowerMgrPlugin.
    - **The AArch64 JIT on the CDs.** 9.2.1 with jit true reached the
      Finder by 90 s; at 423 s it was still there, with the right time in
      the menu bar. 9.1 with jit true is the run above that stopped itself.
    - **Other changes on this branch.**
      - f934d47c and 7ad6c0d7 were cherry-picked from jit-perf: decoded
        blocks die when any of their code is invalidated, and the fault
        dump does not read guest code that is not there.
      - The branch is pushed to GitHub as `newworld`, with draft pull
        request 7. Its screenshots were on an orphan branch, deleted on
        2026-12-28 with the five like it.
    - **9.0.4 Ticks** rose 42 to 44 a second in one run (jit false).
      Probably upstream's interrupt nesting (XLM_IRQ_NEST); not pursued.
    - **A skipped fault every 120 s** on 9.2.2 (ignoresegv): pc 0x102211e4
      and 0x102211f0 in RAM, lr 0x10221604, loading from 0x15038 and
      0x1503c. The current application was Control Strip Extension or
      Folder Actions. Control Strip carries the battery and power modules,
      so this may belong with the stops above. Fixed 2026-12-22: the
      mac-io node (Open faults, guest faults).
    - **Gate for this change** (the build without its temporary prints;
      host load average 6 to 10).
      - 9.0.4 on a fresh copy of the clean disk reached the Finder with
        jit false and with jit true.
      - The 9.1 and 9.2.1 CDs reached the Finder with jit false.
      - 9.2.2 on fresh clones, jit false: five boots (g2, then h1 and h2
        with two emulators at once) reached the Finder in 60 to 90 s. g2
        was still there at 240 s, its Ticks rising 48 to 71 a second.
      - One 9.2.2 boot (g1) was still on the start-up screen at 130 s, with
        a single extension icon. Cause unknown. Whether this change plays a
        part is not known: too few boots before it to compare.
      - No new crash reports.
    - **Who ends a 9.2.2 run that stops by itself** (2026-12-11; fresh
      clones, one emulator at a time, host load average 9 to 21).
      - Runs. With jit true: x1 stopped at about 39 s, j2 at about 100 s;
        x2 and x3 reached the Finder by 70 s and were still there when
        stopped, at 300 and 150 s. With jit false: sh-1, the first boot of
        the stall hunt below, stopped at about 120 s. So it is not the
        JIT's doing.
      - x1 ran under `lldb --batch`, with breakpoints on exit, _exit,
        abort, QuitEmulator and SDL_Quit that print `bt all` and go on.
        lldb did not keep it from stopping.
      - Exit status 0. Only exit was hit, from Quit()
        (main_unix.cpp:1376), from main() (main_unix.cpp:1257) after
        `emul_func()` returned. QuitEmulator was not called, nothing
        aborted, there was no error on stderr and no crash report.
      - So the guest's top-level execute loop returned. At depth 1 only
        the EXEC_RETURN sheep opcode was thought to do that (but jt-2,
        below, stopped with none reached at depth 1): execute_sheep sets
        SPCFLAG_CPU_EXEC_RETURN (compile1 the same in the dyngen JIT), and
        check_spcflags() then returns false. It is meant to be reached only
        inside Execute68k, through the 68k return address that pushes, and
        ExecutePPC, through its trampoline in SheepMem. Which guest code
        reached it is not known yet. The pseudo-kernel does not patch
        PowerOff or the Shutdown Manager, as patch_68k() does for the old
        kernel, so a guest shut-down has no EMUL_RETURN to end in. Not
        checked: whether a guest shut-down ends this way.
      - x1 stopped at the point of boot where g1 stalled: after the
        blinking question-mark disk (10 to 30 s), when the start-up screen
        shows its first extension icon. x2 was at that point at 40 s.
      - The blinking question-mark disk is in every 9.2.2 boot shot at
        10 s intervals, not only in those that stop or stall. x1
        (stopped), x2 and x3 (reached the Finder) show the same two
        pictures, plain disk and disk with "?", by md5, at 10, 20 and 30 s.
        So the ROM does not find the boot disk at its first probes in any
        9.2.2 boot from the disk image, and finds it 20 to 30 s later. The
        probe's timing does not tell the bad boots from the good. Those 30
        s are a boot-time cost of their own, still to be explained. The
        9.2.2 VM boots its disk with no `bootdriver`; the 9.1 and 9.2.1 CD
        VMs use `bootdriver -62`. No early shots of a 9.1 or 9.2.1 boot
        exist yet to compare.
      - A candidate, from reading the code and not yet seen in a run:
        the pseudo-kernel's scheduler (`schedule()` in
        newworld/pseudo_kernel.cpp) loads the next task's registers into
        the running CPU whatever the host's execute depth. If blue blocks
        (MPDelayUntilSys, a wait) inside a nested execute, such as an
        Execute68k from an EmulOp or an interrupt, a task, or blue at
        another depth, goes on in that host frame. An EXEC_RETURN meant
        for one depth can then end another, the top one included. The
        same mismatch, the other way round, could leave a nested execute
        that never returns, which would look like the stall.
      - Every run, stopping or not, takes the skipped fault of the item
        below at that point too, at Ticks 1820 to 2218: 1 s before x1
        stopped, 65 s before j2 did.
      - SS_JIT_STATS at x1's last report: 44655 compiles, 101 failed,
        39866 live blocks, 23 MB of code, 3551 stores over code, no full
        flushes. Nothing out of the ordinary.
      - Next, with the timing lock free, these runs again, with a
        breakpoint on Quit(). It records:
        - the EXEC_RETURN's guest address. pc is left on it, by both the
          interpreter and the A64 JIT, which passes pc to execute_sheep.
          (jt-2, below: the pc was not on one.)
        - which of the two it is: the 68k opcode table's entry for 0xfe41,
          which patch_68k_emul() also installs under the pseudo-kernel, or
          a trampoline in SheepMem.
        - the 68k pc and stack, and the PPC back chain, with ROM addresses
          as offsets.
        - the pseudo-kernel task whose registers are live, and
          execute_depth.
        - CurApName.

        A scratch build then tests the candidate above (2026-12-11). It keeps
        the host execute depth with each saved pseudo-kernel context, and a
        ring of the last 1024 switches: why (blue delays, a task waits or
        ends, an alternate context ends or is preempted), the call that made
        it (KCall slot or sc selector, or the interrupt path), old and new
        task with their pc and lr, the depth each was saved at and the depth
        now, and the glue's nesting of Execute68k, ExecuteMacOS and
        ExecutePPC with the EmulOp or native op that started each. A load at
        another depth than the save is counted and logged at once, up to 40
        lines; the ring is written to the PK log at exit and by a testctl
        command. It also records any EXEC_RETURN reached at depth 1. It
        stays off the branch.
      - **What the switch trace showed** (2026-12-11; 9.2.2, jit false,
        8 fresh clones one at a time, host load average 6 to 15).
        - No pseudo-kernel task switch loaded a context at another host
          depth than the one it was saved at: none in any boot, blue's
          included. None left a nested execute for another context. So the
          candidate above, in its scheduler form, was not seen in these
          boots. All of them reached the Finder; a failing boot may still
          show it.
        - Alternate contexts do cross depths, in every boot. Of 284,000 to
          354,000 that ended per boot (counted up to the dump at the
          Finder), 5,500 to 7,000 resumed the emulator's context at another
          depth than RunAlternateContext saved it at.
          They come in mirrored pairs:
          - an alternate context ends at depth 3, inside the ExecuteMacOS of
            the video VBL native op, inside the Execute68k of the 68k
            interrupt, and resumes the emulator's context saved at depth 2;
          - the next one ends at depth 2 and resumes the one saved at
            depth 3.

          Fewer pairs are 3 and 4 (two interrupts nested) and, early in the
          boot, 1 and 2. In the last 1024 switches of each boot, every
          crossing had its mirror within 8 switches, and the net shift was
          0. The host frames are used out of order, but they come out even.
        - No EXEC_RETURN was reached at depth 1, and none of the 8 stopped
          itself or stalled while it was watched. All reached the Finder,
          where seen by 66 to 80 s. But only four were watched for 140 to
          240 s. The other four were stopped at the Finder at 70 to 82 s,
          and of the earlier stops, j2's came at about 100 s and sh-1's at
          about 120 s. No failing boot has been traced, and these boots are
          too few and too short to say whether the trace changes the odds.
        - The candidate now: a crossing that misses its mirror. Suppose the
          emulator's context saved at depth 2 resumes at depth 1 and no
          mirror follows. The interrupt's EXEC_RETURN is then reached at
          depth 1, which is how the runs that stop themselves end. The
          opposite case leaves a nested frame that never returns. Not seen
          yet, and not the cause of the one failing boot traced so far
          (jt-2, below).
        - The hunt's test for the Finder was wrong. CurApName flips between
          Finder, Control Strip Extension and Folder Actions at the desktop,
          so the hunt called four boots stalls that were at the Finder:
          three by their shots, one by its later CurApName readings. The
          hunt now counts one Finder reading. g1's stall was judged from a
          shot, so it stands.
        - Next: the same build with jit true, where 2 of 4 boots stopped
          themselves, to catch one with the ring, watching every boot for 300
          s even after the Finder; and a count of unmirrored crossings over
          the whole boot, not only the last 1024 switches.
      - **What the jit-true switch-trace boots showed** (2026-12-11; 9.2.2,
        jit true, fresh clones one at a time, each to be watched to 300 s;
        host load average 4.5 to 5.6 before each boot and after jt-1, 7.8
        to 9.7 at the end, so the times are provisional).
        - The scratch build now also keeps an account of crossings over the
          whole boot: each crossing is held open until its mirror comes.
        - jt-1 reached the Finder at 74 s and was still there at 301 s.
          7,854 crossings, all paired with their mirror, never more than one
          open at a time; the net shift stayed between 0 and 1.
        - jt-2 reached the Finder at 111 s and stopped itself at 224 s,
          exit status 0, through Quit() as before. The hunt ended there, at
          its first stop.
          - 7,270 crossings, all paired, none open at the end, never more
            than one open; the longest wait for a mirror was 104 alternate
            contexts. No unmirrored crossing came before the end, so the
            crossing candidate above does not explain this stop.
          - No EXEC_RETURN was reached at depth 1.
          - At Quit(), execute_depth was 0. The PPC pc was on the word
            after the sheep opcode in the 68k opcode table's entry for
            EMUL_OP_IRQ (0xfe6b): in the 68k level-1 interrupt handler, just
            after the interrupt's EmulOp came back. The last nest to end was
            that interrupt's. spcflags held TRIGGER_INTERRUPT, still
            pending, and JIT_EXEC_RETURN, which is set when code is
            invalidated. CurApName was Control Strip Extension; no pseudo-kernel
            alternate context was running.
          - So the top loop ended on an EXEC_RETURN flag that no EXEC_RETURN
            at depth 1 had set, just after an EmulOp whose nested executes
            each end with one.
        - The candidate now: the special-flag word is not updated
          atomically on AArch64 hosts. basic_spcflags
          (kpx_cpu/src/cpu/spcflags.hpp) guards set() and clear() with a
          spinlock, but Unix/sysdeps.h defines test-and-set only for
          PowerPC, x86, s390, Alpha, SPARC and 32-bit ARM. On arm64 the
          spinlock functions are empty, and the built TriggerInterrupt is a
          plain load, OR and store on the mask. The tick thread, the timer
          thread and the audio callback call TriggerInterrupt, while the CPU
          runs on the main thread; the timer thread was still there at
          jt-2's exit. Suppose the CPU thread clears a nested execute's
          EXEC_RETURN between another thread's load and its store. The store
          then writes the flag back, and the next check, in the loop above,
          ends that loop too. At depth 1 that is a stop with exit status 0
          and no guest shut-down.
          - What jt-2 shows fits: the stop came just after an EmulOp whose
            nested execute ended with EXEC_RETURN, and TRIGGER_INTERRUPT was
            left pending, since check_spcflags returns on EXEC_RETURN before
            it looks at the other flags. The write-back itself was not
            seen. Only jt-2 has registers. The earlier stops (x1 and j2 with
            jit true, sh-1 with jit false) are consistent with it, the
            jit-false one included, as the flag code is the same with and
            without the JIT, but they do not show it.
          - The same race can also drop a flag: a lost TRIGGER_INTERRUPT or
            HANDLE_INTERRUPT delays an interrupt. A guess, not checked: a
            written-back EXEC_RETURN at a nested depth ends that execute
            early, and a lost interrupt could hold up a wait; either might
            be behind the stall (g1).
          - Upstream SheepShaver runs the same code on arm64 hosts, and
            9.0.4 runs the same flag code. Not checked whether either ever
            stops this way.
          - Open: no silent stop of a 9.0.4 guest is recorded here, though
            9.0.4 runs long sessions on this host. If the race is the
            cause, the pseudo-kernel must widen its window, for instance by
            slower interrupt handling, so that triggers come as an
            interrupt's nested executes end (jt-2's pending trigger fits
            that). Otherwise the cause is the pseudo-kernel's own.
        - Next, under the timing lock:
          - first, a direct sighting: the scratch build keeps, on the CPU
            thread only and apart from the mask, a count of EXEC_RETURN
            flags set less those taken, and prints it when the depth-1 loop
            ends. 0 there means another thread wrote the flag back, the
            race; 1 means a real one went untaken, a logic path. One failing
            boot decides it; eight clean boots after a fix would not, since
            at a true rate nearer 1 in 5 they come about one time in six by
            chance.
          - then the fix: atomic OR and AND on the mask (compiler builtins,
            or a test-and-set for arm64 in sysdeps.h, which would also cover
            the other spinlock users), with the member layout unchanged for
            the Windows build's dyngen offsets, and a path for every host
            without test-and-set, arm64 Linux among them. Then at least 8
            boots of 9.2.2 with jit true, watched to 300 s, and 9.0.4 on a
            clean disk.
      - **The race, seen** (2026-12-11; 9.2.2, jit true, fresh clones one
        at a time under the timing lock, host load average 6 to 8).
        - The scratch build now also counts, on the CPU thread and apart
          from the mask, the EXEC_RETURN flags execute_sheep sets and those
          check_spcflags takes, and prints both when the depth-1 loop ends.
        - xr-1 to xr-3 reached the Finder by 73 to 80 s and were still
          there at 300 s. Sets equalled takes (28,110 to 28,484), and
          nothing was taken that had not been set.
        - xr-4 reached the Finder at 106 s and stopped itself at 248 s,
          exit status 0 through Quit() as before. At the end: 23,959 sets,
          23,960 takes, none pending. The extra take was at depth 1, with
          the mask at 3 (EXEC_RETURN and TRIGGER_INTERRUPT). pc was on the
          word after EMUL_OP_IRQ's sheep opcode in the 68k opcode table, as
          in jt-2.
        - So the stop is the race above. The CPU thread cleared a nested
          execute's EXEC_RETURN between TriggerInterrupt's load and store on
          another thread. That store put the flag back with the interrupt
          bit, and the top loop took it. 1 boot in 4 here. All crossings
          were paired in all four boots, so the crossing candidate plays no
          part.
      - **The fix** is on its own branch from main, `arm64-spinlock`, with
        draft pull request 10, as it is not NewWorld's.
        - Unix/sysdeps.h gives every GCC or Clang host with no test-and-set
          of its own one built on `__sync_lock_test_and_set`, and unlocks
          there with a release store (`__sync_lock_release`). Hosts with
          their own assembly keep it. No layout changes.
        - The A64 JIT reads and writes no flags inline, so it needs no
          change.
        - The pull request has the audit of every spinlock user.
        - Gates. The fix's commit on main ran the JIT self-test (0 of 25
          failed) and 3 seamless 9.0.4 boots, each to the Finder and shut
          down. For 9.2.2, the fix was cherry-picked onto the counting build
          (scratch, not on any pushed branch). 12 boots of 9.2.2 with jit
          true, each watched to 300 s, one at a time for most of the run:
          all 12 at the Finder by 62 to 100 s and still running at 300 s,
          with no stops and no stalls. Where read (10 of 12), sets equalled
          takes (28,419 to 28,780). No new crash reports. Host load average
          5 to 18. Before the fix, 4 of 10 such boots had stopped.
        - In two of the 12 (sp-6, sp-9) the readings at 300 s failed. The
          stall hunt ends by killing lldb, which sometimes leaves the
          emulator stopped; a log of the process state caught that in sp-9.
          A fault of the scratch harness, not of the guest.
        - Harness fixed (2026-12-11): lldb now detaches itself before the
          end readings (an interrupt, after which the batch session quits);
          a stopped emulator is sent SIGCONT; lldb is killed only after its
          emulator has ended. On a test process taking 60 Hz timer signals,
          killing lldb left it stopped in 1 of 8 rounds; the new way left
          none stopped in 16, 3 of which needed the SIGCONT.
        - The Quake III timedemo against main waits for a timing slot.
      - **9.0.4.** The user has never noticed a 9.0.4 VM closing by itself
        with no error. That is their recollection, not a count. 9.0.4 runs
        the same flag code. Not known: why 9.2.2 under the pseudo-kernel
        meets the race so much more often. Not measured: how often 9.0.4
        sets EXEC_RETURN and triggers interrupts.
    - **Open: the boot disk is found 20 to 30 s late** (2026-12-11). Every
      9.2.2 boot from the disk image shows the blinking question-mark disk
      from about 10 s to 30 s (above), good boots as well, so the ROM's
      first probes for a boot disk fail and a later one succeeds. That is
      about 30 s of every 9.2.2 boot. Not yet known: whether the delay is in
      our disk driver's answers to the ROM (driver install, the first
      reads, the drive queue), in the ROM waiting for a device that never
      answers before it falls back to the disk, or in what we report about
      the boot device. Not checked: whether 9.0.4 boots show it.
      - A 9.1 CD boot (`bootdriver -62`, jit true, a blank disk beside it;
        shots every 3 s) shows it too. The plain disk and the disk with
        "?", with the same md5s as in 9.2.2, alternate from 6 to 27 s. The
        Mac OS 9.1 start-up screen is up at 33 s, and the CD's Finder by
        39 s. So the wait is neither the 9.2.2 disk image's nor a missing
        `bootdriver`'s: the ROM probes for about 25 s before it boots from
        either device.
      - Next: a trace of the disk and CD drivers' calls, and of the ROM's
        device probes, in the first 30 s.
    - **The early 9.2.2 stall** (jit false). The hunt boots single fresh
      clones and, if one is not at the Finder at 130 s, samples the
      emulator for 10 s, reads CurApName and Ticks twice, takes shots and
      the pseudo-kernel's once-a-second pc lines, to tell a stuck guest
      from a slow one. Its first boot stopped itself (above); the second
      was stopped early because the timing lock was taken. Since the
      Ticks fix, 12 boots of 9.2.2: 7 reached the Finder (g2, h1 and h2 in
      pairs, x2, x3), 1 stalled (g1), 3 stopped by themselves (j2, x1,
      sh-1), 1 was cut short (sh-2). The switch-trace build's 8 boots
      (above) all reached the Finder, four of them watched only to about 80
      s. So 20 boots in all: 15 at the Finder, 1 stall, 3 stopped, 1 cut
      short. The jit-true switch-trace boots (above) add jt-1 at the Finder
      and jt-2, which reached the Finder and then stopped: 22 boots, 16 at
      the Finder, 1 stall, 4 stopped, 1 cut short. With jit true 3 of 6
      stopped (x1, j2, jt-2); with jit false 1 of 16 (sh-1). Too few to
      compare. No stall caught with the hunt yet. The counting boots
      (xr-1 to xr-4, above) add three at the Finder and one stop: 26 boots,
      19 at the Finder, 1 stall, 5 stopped, 1 cut short; with jit true 4
      of 10 stopped. All before the spinlock fix.
    - **Timing.** After this item, boot times and Ticks rates are to be
      taken under the shared timing lock, with the load average recorded.
      This item's rates were taken without it, under the loads given.
18. **main merged into newworld (2026-12-11).** newworld was 26 commits
    ahead of main and 90 behind; main came in with a merge commit, with no
    rebase. There were no conflicts: git merged COPYRIGHT, PLAN.md,
    README.md, the Xcode project, main_unix.cpp, sheepshaver_glue.cpp,
    ppc-cpu.cpp, ppc-cpu.hpp and ppc-execute.cpp by itself. The files both
    sides changed were then read by hand:
    - powerpc_cpu: newworld adds a method (`registers()`) and no member, so
      the layout the Windows dyngen templates depend on is unchanged.
    - The JIT still sends opcode 6 (EmulOps and EXEC_NATIVE) through
      execute_sheep, where the pseudo-kernel's trap is caught, and leaves sc
      to the interpreter. main's JIT changes (native floating point, icbi
      held until isync, the frame-buffer range, block dispatch) touch
      neither path.
    - icbi: main's JIT now keeps icbi lines pending until isync, as the
      interpreter already did. The only guest code the pseudo-kernel
      writes, the ROM shadow, is written at start, before anything is
      compiled.
    - main carries the spinlock fix (#10), so newworld builds no longer need
      it cherry-picked.
    - The merged build's boots (Release, `screen win/1024/768`, fresh disk
      clones, two at a time, untimed; host load 13, then 4 to 6). Seconds
      from launch to the Finder in front, then how long it was left running:

      | Guest | jit false | jit true |
      |---|---|---|
      | 9.2.2, installed disk | 35 s; ran 240 s | 37 s; ran 300 s, no quit |
      | 9.2.1 install CD | 33 s; ran 90 s | not run |
      | 9.1 install CD | 32 s; ran 90 s | not run |
      | 9.0.4, its own ROM | 9 s; ran 90 s | 7 s; ran 90 s |

      No crash reports. The build carried one local line, not committed, that
      creates the window hidden, so that the runs stayed off the screen. The
      Quake III demo on this build is still to run.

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

2026-12-20: the 9.2.2 start-up search for a network disk (".LANDisk",
which this machine does not have) waits 1500 ticks (25 s) for it, with the
flashing question mark on screen. Its timeout is now 60 ticks (1 s): the
ROM patch at 0x367a (rom_patches.cpp, patch_68k_pk), guarded by the NanoKernel
v02.28 and the search code. A branch straight to the timeout (bcs.s to bra.s)
stalled in 6 of its 12 runs, so it was dropped; the 1 s timeout stalled in 0 of 12.
2026-12-23: the guard is the search code and the driver's name alone, so the
ROMs of 9.1, 9.2.1 and 9.2.2 (v02.21, v02.24, v02.27) get the 1 s timeout too
("Fix wave", Network search at start).
Boot to the desktop with the JIT on, the user config: about 37 s before, 12.5 to 13 s after. The question mark now ends at about 2.5 s, not 26 s.

2026-12-21 (newworld-win64-pk): the pseudo-kernel runs on 64-bit Windows: the second kernel page is reached through a pointer, and the mac-io latch and ROM shadow lie past 4 GB at the guest block's base plus their addresses, reserved with the block. 9.2.2 boots there with and without the JIT. The dyngen JIT chained a conditional branch's fall-through into the next page, which range invalidation then left pointing at removed blocks (1 start in 20 stopped on an illegal instruction); fixed for every dyngen host.

2026-12-21 (fix/win64-031): on 64-bit Windows both kernel pages are now mapped at the guest block's base plus their addresses (two views of one section, as on 32-bit Windows; the block ends at 0x5fff0000 and vm_init places it where both are free), so a memory access tests no address: the two tests of the pk port had cost the Quake III timedemo a fifth of its frame rate under the JIT. A change of the guest's resolution no longer stops the emulator there: the block's allocator (vm_bulk.h, `tests/vmalloc/run.sh`) gives the frame buffer its old place again.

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
- Fixed (2026-12-25): mtfsfi cleared field crfD instead of writing IMM
  there, for every field but 7 (the rounding mode), on every engine.
  The `fpscr-moves` set checks mtfsfi, mtfsf, mtfsb0, mtfsb1 and mcrfs
  against values worked out from the manual.
- Added (2026-12-26): `int-chains`, 40000 made-up runs of integer, CR and
  XER instructions and branches, compiled against interpreted. The
  AArch64 JIT keeps CR0 pending from one instruction to the next, which
  one-instruction rows and `fp-chains` never tested; with the flush in
  mfcr taken out, 740 of the 40000 runs fail. Passes on the AArch64 JIT
  (macOS and Linux on AArch64) and dyngen (Linux on x86-64).
- Added (2026-12-26): `pk-switch`, an inexact fadd, then sc or the
  pseudo-kernel's trap taken by a stand-in that switches the FPSCR, then
  mffs and two fadds, on every leg: the FPSCR the switch is given, the
  one it loads, and the rounding after it.
- Fixed (2026-12-26): with FPSCR[OE] or [UE] set, an overflowing or tiny
  result of the scalar FP arithmetic and frsp is now the manual's,
  exponent adjusted by 1536 (192 for single precision), on every engine:
  each sends these instructions to the interpreter's handler while either
  bit is set. An frsp result still outside a single's range is delivered
  in double format (the manual's D.4.1). 23 `fpx` baseline lines
  changed, 61 cases in all; `fp-adjusted` and `tests/isa/fp_adjusted.py`
  check them. Not changed:
  fres and frsqrte, and `SS_JIT_FP_INLINE=0`'s precompiled ops.
- Fixed (2026-12-27): the fmadd family with an addend of ±0 and a product
  that overflows with OE set or is tiny with UE set rounded a stand-in
  addend in, which set XX and FI on exact products and moved ties and
  directed roundings by an ulp. Now the product alone is rounded once;
  `fp-adjusted` has 32 rows of it, each with +0 and -0 in all four modes.
- Done (2026-12-27): the interpreter no longer tests OE and UE at each FP
  operation. Blocks decoded while both are clear get handlers without the
  test; setting either drops the decoded blocks (`fp_enables_set` in
  `ppc-cpu.cpp` lists every FPSCR writer). `pk-enables` checks a switch to
  a task with either bit set; `SS_FP_FAST=0` and the
  `PPC_FP_ENABLES_ASSERT` build are for faults.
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
- Found on x86: the interpreter's mathlib_fmadd (fmadd and its kin)
  never called fma(), so it rounded twice where clang does not fuse it,
  as on x86 (vmaddfp calls fmaf since #24). Fixed on x86-64 hosts with
  FMA3 (2026-12-27), in the interpreter and the dyngen JIT; without FMA3,
  and on 32-bit x86, it still rounds twice, for speed (`SS_FMADD=libm`
  rounds once there, slowly). GCC's x87 code rounds
  fdiv twice (64-bit precision, then double). op_cvt_fp2si converted to int64 unchecked,
  so vctsxs and vctuxs saturated large values low (fixed 2026-12-23). On Linux x86 the
  precompiled dyngen templates need real addressing (since 2026-12-22
  x86-64 compiles its ops for direct addressing instead). The arm64 baseline is wrong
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

- The dyngen JIT on Windows x86-64 (win64-jit): compiles everything,
  FP arithmetic included since 2026-12-22. Next:

**OpenGL against Apple's 1.2.4 (2026-12-23).** The target is Apple's
last OpenGL for Mac OS 9 (1.2.4, in 9.2.2) as its software renderer
behaves: GL_VERSION "1.1" with 17 extensions, 473 exports. Each call is
matched to what Apple's does. From 2026-12-23 Apple's library is the
measure for the API's surface (exports, strings, limits, errors); where
its software renderer left something out or took a shortcut (logic ops,
glDrawRangeElements, constant blend factors, the second texture unit,
GL_CLAMP, auxiliary buffers, polygon smooth), what OpenGL expects is to
be done in full: a pass over those follows. Better pictures than the original (anti-aliasing, anisotropic filtering,
upscaling) are later work, as options. Three tools measure Apple's
library in a 9.2.2 guest and the tests repeat the calls with no guest
(AGENTS.md, "GPU, RAVE and OpenGL").

- *Semantics* (`mkgloracle.py`, `test_oracle`): 13,650 calls; 13,220
  answers as Apple's, 26 differ for a reason in `oracle_exceptions.txt`
  (4,010 at the start). Apple's 473 exports, with a layout number the
  emulator checks; arguments checked as Apple's checks them
  (`gl_check.cpp`); every glGet name and limit; attribute groups
  (`gl_attrib.cpp`); lists that copy what pointers point to; selection,
  feedback, evaluators; the agl calls. In the guest 53 lines differ:
  those, our vendor and renderer strings, and agl lines that describe
  our renderer.
- *Pixels* (`mkglscript.py`, `test_script`): every format and type of
  glDrawPixels, glReadPixels and glTexImage and their kin, pixel store,
  transfer and maps, glCopyPixels, depth and stencil pictures, 1D
  textures, proxies, the accumulation buffer, both stipples, on the CPU
  (`gl_image.h`, `gl_pixelio.cpp`, `gl_values.cpp`). 6,807 calls and
  2,032 regions; 53 differences kept, each with its reason in
  `tests/opengl/apple/*.known.txt`.
- *The GPU side* (`mkglstate.py`): blend equations, the blend colour,
  logic ops, every texture environment on every base format, the LOD
  bias, rescaled normals, the specular vector, hints, points and lines
  as Apple's draws them. Answers 232 of 232 as Apple's, draws 116 of
  131, shapes 168 of 170.
- *Named*: glGetString gives Apple's 17 extensions in its order
  (`gl_query.cpp`); `GL_EXTENSIONS=""` gives the old empty string.
- *Auxiliary buffers* (2026-12-23): GL_AUX0 to GL_AUX3, four for every
  context as in Apple's (`AUX_BUFFERS`): colour buffers of the
  drawable's size that share its depth and stencil buffers, made on the
  GPU when first named (`select_buffers`, `gpu::TargetNewColor`).
  Apple's has them working, so this one is matched, not a shortcut:
  `scripts/aux.py` gives the same 213 errors and 44 of 46 regions; the
  two that stay are Apple's glReadPixels writing nothing after
  glDrawBuffer(GL_NONE).
- *Different on purpose*: vendor and renderer strings are ours. The depth bits said
  are Apple's 32, the buffer is the GPU's (`DEPTH_BITS_SAID`). A bitmap
  that crosses the scissor box is clipped to it, as OpenGL says (Apple's
  draws three stray pixels of it). The second texture unit draws by the ARB's rules:
  Apple's keeps its state and then draws with no texture at all while
  unit 1 is on. A blend subtraction below 0 is 0 (Apple's: 255); min
  and max ignore the blend factors (Apple's applies them). Past a
  texture's edge GL_CLAMP with GL_LINEAR mixes edge and border by halves,
  as OpenGL says (Apple's goes on to the border alone).
- *Open*: on 64-bit Windows the Quake III timedemo is 2% slower than
  before when no extensions are named (`GL_EXTENSIONS=" "`), and 4%
  faster with them (two texture units); on macOS -0.5% and +5%. The
  cause of the 2% is not looked into.
- *The specification, state and errors* (2026-12-23, `test_spec_core`,
  338 checks): glDrawRangeElements draws; the constant blend factors
  blend (through the GPU's blend constant; a colour and an alpha
  constant together in two passes) and every factor is taken on both
  sides; aglUseFont makes lists of the font's bitmaps and aglSetOffScreen
  draws into memory; images are kept in display lists. To the 1.2.1
  text: glAccum's errors, signs and clamp; glGet's integers (6.1.2) and
  values as set; signed colours and normals (table 2.6); the raster
  position; texture formats, errors, completeness and residence; swapped
  and packed pixels; stencil bitmaps and masks; feedback's colours; and
  the error the text names for each call of 1.1. Apple's limits stay
  (a modelview stack of 25, where the text asks 32). The oracle now
  answers 13,048 as Apple's and 198 otherwise, the scripts 329, each
  with its section. The measured script results left the tree
  (`GL_APPLE_DIR`). Left: AGL_SWAP_RECT and AGL_BUFFER_RECT; the imaging
  subset's calls still do nothing (the text asks GL_INVALID_OPERATION
  until they are done); aglUseFont is not yet run in a guest.
- *After the four branches* (2026-12-23):
  - GL_ALIASED_POINT_SIZE_RANGE and GL_ALIASED_LINE_WIDTH_RANGE answer 1
    to 50 and 1 to 10, as drawn. glGetTexImage applies no pixel transfer
    (6.1.4; Apple's applies scale and bias).
  - Very many vertices: the GPU side sends what waits at 262,144
    vertices, a glBegin keeps 6,144 and draws the rest in parts
    (`draw_part` in `gl_vertex.cpp`; a polygon is not parted), and array
    draws of more than 65,536 go the same way. No memory for a primitive
    is GL_OUT_OF_MEMORY. A 32-bit emulator ended with `std::bad_alloc`
    at about a million vertices a frame before.
  - AGL_SWAP_RECT and AGL_BUFFER_RECT, as Apple's 1.2.4 showed them in a
    guest (`mkgltest.py --swaprect`, `--bufferrect`): x and y from the
    window's bottom left; the buffer rectangle is the drawable and the
    viewport stays. A swap of a rectangle waits for its picture.
- *OpenGL 1.2* (2026-12-23; `gl_texture3d.cpp`, `gl_compressed.cpp`,
  `gl_s3tc.h`, `tests/opengl/test_gl12.cpp`): the calls Apple's exports
  as stubs are made to the specification.
  - 3D textures (128 texels a side at most). GL_CLAMP under a linear
    filter samples their border, its colour or the images' border
    texels, on each of the three axes (`sample_by_hand3`), in a
    fragment shader of its own that only such draws take
    (`fragment_volume`): in the one shader, Mesa's driver for the
    Raspberry Pi took minutes over the first draw of any program.
  - Compressed textures: the generic formats keep the image as it is;
    S3TC (DXT1, DXT3, DXT5) is decoded for the GPU and encoded from
    glTexImage2D.
  - The secondary colour, the colour sum and lighting's separate
    specular colour, through a second vertex buffer that only such
    draws fill (`gpu::VertexMore`).
  - GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL and the level of
    detail's range for every texture. The level of detail, and so the
    choice between the two filters, is counted from the base level: a
    1D or 2D texture with a base level above 0 is sampled in the
    fragment shader (`gpu::State::hand_base`; it costs only there), a
    3D one has a GPU texture that starts at its base level. Without
    mipmaps a sampler's range of levels of detail goes to a quarter,
    not 0, or it would magnify everywhere. `gltest` compares every
    pixel with a reference of 3.8.5 to 3.8.7 (`lod_tests`).
  - Named after Apple's 17: GL_ARB_texture_compression,
    GL_EXT_texture_compression_s3tc, GL_EXT_secondary_color,
    GL_EXT_separate_specular_color, GL_SGIS_texture_lod; then
    GL_EXT_texture3D and GL_EXT_draw_range_elements, whose calls
    (glTexImage3DEXT, glTexSubImage3DEXT, glCopyTexSubImage3DEXT,
    glDrawRangeElementsEXT) the library exports after Apple's;
    GL_EXT_compiled_vertex_array; GL_EXT_blend_logic_op
    (glBlendEquation(GL_LOGIC_OP), which Apple's refused); and
    GL_EXT_packed_pixels. A name is added only once its extension is
    made as its registry text has it. Not named: anisotropic filtering
    (kept, not drawn). The five combiner extensions are named too
    (below).
  - GL_VERSION says "1.2" (2026-12-24, the owner's decision: try it and
    watch what programs do; Apple's says "1.1"). It is one constant,
    `gl::version_string` in `gl_context.h`.
    `tests/opengl/test_gl12_version.inc` walks every command and name
    OpenGL 1.2 added (the registry's list: 4 commands, 41 names; a name
    without a check fails) and the imaging subset's 34 commands, and
    `gltest` reads the string as a program does.
- *What the GPU draws, to the 1.2.1 text (2026-12-23)*: SDL's GPU API has
  no logic ops, no read of the target and no sampler borders on any back
  end, so the fragment shader does them. Logic ops are bitwise on the
  colour buffer: the shader reads a copy of the target, and a draw is cut
  into batches of triangles that do not overlap, with a copy of each
  batch's rectangle first (so a logic-op draw costs passes and copies;
  nothing when off). Smooth points, lines and polygons are drawn by
  coverage (`gpu::DrawCovered`); sizes and widths are held to 50 and 10.
  GL_CLAMP under a linear filter samples the border colour or border
  texels, 1D, 2D and 3D, at every level (`sample_by_hand`). glBitmap,
  glDrawPixels and glCopyPixels fragments are textured and fogged, and
  the polygon stipple is a mask over the pixels that leaves both texture
  units alone (`gpu::State::image`). Left: a smooth polygon of more than
  four corners is right only where no third edge is within a pixel, and
  a smooth polygon has neither the secondary colour nor a 3D texture's
  third coordinate.
- *The texture environment as a combiner (2026-12-23)*: GL_COMBINE is
  drawn, to the texts of GL_EXT_texture_env_combine,
  GL_ARB_texture_env_combine (GL_SUBTRACT_ARB; every operand for the
  third argument, where the EXT text allows one: the ARB's holds) and
  the two texture_env_dot3 extensions (the EXT's dot products are not
  scaled, the ARB's are), and GL_ARB_texture_env_crossbar (the other
  unit's texture as a source; a unit that takes the texture of a unit
  that is off or has no complete texture blends nothing, and only the
  arguments its functions take count as taking it); all five are named.
  A unit's combiner is `gpu::Combine`, drawn by `combine_unit` in the
  fragment shader, which is compiled a second time with it
  (`COMBINERS`): every other draw keeps the shader of before. That
  second shader is made on a thread of its own from the time a context
  is made (`gpu::PrepareCombiners`), and a draw that comes first waits
  for it: Metal compiles it from source, most of a second the first
  time a build runs. Where
  one unit is a combiner the other is drawn as one too: every older
  environment is a combiner for each base format (`combiner_of` in
  `gl_draw.cpp`). Fog then follows both units; the older way put it in
  after unit 0, so fog with a second unit, and fog after GL_ADD (whose
  sum was not clamped first), are drawn as combiners as well. Draws
  without any of that keep their state as it was.
  `tests/opengl/texenv_cases.inc` works out each case from the texts,
  for the software GPU and for `gltest`.
- *The four branches together (2026-12-23)*: auxiliary buffers, the
  specification's core, OpenGL 1.2 and the GPU's part are one tree. A
  vertex's extra values (`gpu::VertexMore`) go in a second vertex
  buffer, or inside `gpu::Cover` for a draw by coverage. The measured
  answers of Apple's library are out of the tree (`GL_APPLE_DIR`).
  Against the tree before the four, gltest bench was 1.0% (immediate)
  to 3.2% (clipped) slower, from the vertex record (`Vtx`), 112 bytes
  where it was 84. Fixed (2026-12-25): the back colours of two-sided
  lighting are in a record of their own (`VtxBack`), `Vtx` is 84 bytes
  again, and gltest bench is up to 3.3% faster on Direct3D 12 and 5.1%
  on the Pi. Padding `Vtx` to 96 gave 0.4 to 3.7% of that back on the
  Pi, and is not done. Feedback's own record (`FVtx`) is padded to 112
  bytes: at 100, glRenderMode's cases on the Pi were 6 to 9% slower than
  before in the whole guest bench, though 0.7% alone (cause not known).
  Left: they are still 0.7 to 1.4% slower there. The Quake III timedemo
  is 9.5% faster with the names given now (it draws locked arrays), and
  3% slower with only the names of before. The numbers are in the commit
  messages.
- *The imaging subset (2026-12-23; `gl_imaging.h`, `gl_imaging.cpp`,
  `tests/opengl/test_imaging.cpp`)*: colour tables, convolution (1D, 2D,
  separable; the three border modes), the colour matrix and its stack,
  the histogram and the minimum and maximum, as OpenGL 1.2.1 has them, in
  the pixel transfer of glDrawPixels, glReadPixels, glCopyPixels and the
  texture image calls. All on the CPU, on floats; an image meets it only
  when a stage is on or the colour matrix or the scale and bias after it
  are not the identity, which is asked once an image.
  GL_ARB_imaging and GL_SGI_color_matrix are named. Limits: tables and
  histograms 65536 wide, filters 11 by 11, a stack of 10. Choices where
  the text leaves room or is not followed: histogram counts are returned
  as the numbers they are, held to the type's range, not scaled as
  colours; glReadPixels under a stage writes every pixel of the result,
  those from outside the window too. glGetTexImage has no pixel transfer
  and no imaging stage (1.2.1, 6.1.4; Apple's applies the scale, bias and
  maps).
- *The five branches together (2026-12-24)*: the pieces after the four,
  the base level and 3D borders, the combiners, the imaging subset and
  the guest benchmark are one tree. The fragment shader has four
  variants (five with `LEAN`, below): plain, 3D sampling by hand (`VOLUME_BY_HAND`), combiners
  (`COMBINERS`) and both; `mkshaders.py` takes a stage's macros as a
  tuple. The fourth is made at the first draw that needs it. A
  pipeline's key has a bit for each of the two (61 and 62), and `gltest`
  draws a combiner on each unit over every texture sampled by hand.
  Against the tree before the five, gltest bench is within 0.5% on
  every path and the Quake III timedemo 0.8% slower (139.0 to 137.9
  frames a second, seven rounds in turn); against the tree before the
  four it stays 1.4% to 2.8% slower (the vertex record, above).
- *Not done*: an antialiased polygon's secondary colour and third texture
  coordinate.

**OpenGL call timings in a guest (gl-bench, 2026-12-23).**
`tools/gl/glbench.py` runs "SheepRazor GL Bench" (875 cases, every
export of the library; AGENTS.md, "GPU, RAVE and OpenGL") and keeps one
baseline a platform in `tests/opengl/bench`. Five boots give medians
that repeat within 1.5%; the tolerance is 5%, 10% for uploads,
read-backs and swaps. First reading, the same on every host: calls that
only set state cost 30 to 120 ns and vertices 45 to 180 ns, level with
or ahead of Apple's software renderer, and fills are the GPU's. What is
slow is every meeting with the GPU: a read-back or a swap costs 0.4 ms
on Apple silicon and 2 to 3 ms on the Linux hosts, whatever its size
(Apple's library: 4 to 40 us); `glBitmap` and a small `glDrawPixels`
cost 27 us a call there and 0.5 ms on Direct3D 12; a `glClear` between
draws of one frame, or a `glTexImage2D` of a texture just drawn with,
can cost a whole 60 Hz period. On 32-bit Windows a frame of a million
immediate-mode vertices ended the emulator with an uncaught
`std::bad_alloc`. The four steps that followed (find the wait behind the
clear and the re-specified texture; keep one texture for `glBitmap` and
`glDrawPixels`; a read-back that does not wait for a whole frame; catch
the allocation failure) are done: below.

Retaken on the merged tree (2026-12-24), five runs a platform: 869
cases ok and 6 that answer the error their extension's text asks; none
is BAD or absent (49 and 75 before), and a five-run check against each
new baseline finds no case slower. Against the first baselines:
- A filled pixel cost 8 times more on the Raspberry Pi (1.6 to 12.6
  ns), 2.6 times on the Linux x86-64 host, 2.5 times on Apple silicon
  and the same on Windows. Cause: the one fragment shader. Each part
  added to it sits behind a uniform, and those drivers charge every
  fragment for parts it does not run. By `gltest fill` on each branch,
  the cost came with the logic ops, coverage and sampling by hand
  (1.7 to 8.0 ns on the Pi, where the sampling by hand alone is 9 of
  the final 12.4) and with 3D textures and the colour sum (1.7 to 2.1),
  and the two together gave 11.8; on the Mac no part is more than a
  tenth and all together are half.
  Fixed (2026-12-24): a fifth variant, `LEAN`, without the picture over
  the pixels, sampling by hand, 3D, the colour sum, coverage and logic
  ops, for the batches that have none (`lean_draw()`; pipeline key bit
  63). Same colours: gltest, RAVE's scenes on the GPU and the bench's
  checks do not change. A filled pixel is now 1.70 ns on the Pi, 0.120
  on Linux x86-64 and 0.0143 on the Mac; baselines retaken. Draws that
  use one of those parts still pay for all of them (on the Pi 12.6 to
  18.7 ns: a combiner, a 3D texture, a secondary colour, a logic op, a
  stipple, GL_POLYGON_SMOOTH). Since 2026-12-25 the whole shader and
  the combiners' also come without the sampling by hand, for draws
  whose units all sample with the sampler (`sampled_draw()`; key bits
  61 to 63 hold the variant): on the Pi those draws are 2.3 to 3.9
  times faster (a combiner 18.4 to 7.9 ns a pixel), with no change on
  Metal, Direct3D 12 or Vulkan on NVIDIA.
- Texture images of unsigned bytes go in as bytes, without floats
  (2026-12-25): uploads take half the time on the Mac and a fortieth
  on 32-bit Windows.
- A clear between draws of one frame costs a tenth of before on the
  Mac and the Linux hosts.
- glPushAttrib with glPopAttrib costs 0.1 us more than before the last
  five branches: the saved record grew with the combiners and the
  imaging state, and is made and copied whole at each push.
- 32-bit Windows: the frame of a million vertices is cured, and so is
  the case that binds 1024 textures in turn at a 100 ms budget. SDL's
  Direct3D 12 back end takes a new pair of descriptor heaps each time a
  command buffer fills its sampler heap (2048, 341 batches) and gives
  them back only when the command buffer is done; thousands of batches
  in one frame ran a 32-bit emulator out of room, and SDL read through
  the null heap. On Direct3D 12, flush() now sends a command buffer
  every 341 batches, with at most three on the GPU at once.
- Small pictures (2026-12-26, perf/gl-pictures): glBitmap, glDrawPixels
  and glCopyPixels of up to 256 pixels a side share one texture a
  context, and a row of them goes to the GPU as one upload. 64 glBitmap
  and a glFlush: 1558 to 46 us on the Mac, 3220 to 136 on the Pi 5,
  27243 to 264 on Direct3D 12.
- Texture uploads (2026-12-26, perf/gl-waits): every upload waits in one
  ring of transfer memory and goes to the GPU at the head of the next
  command buffer, instead of in a transfer buffer and a command buffer
  of its own. A glTexImage2D of 256 by 256 with a triangle and a
  glFlush: 459 to 140 us on Direct3D 12, 221 to 165 on Linux x86-64.
- Read-backs (2026-12-26, perf/gl-waits): glReadPixels takes only the
  part asked for from the GPU (`gpu::FinishRect`), and nothing when
  nothing was drawn or cleared since a read-back held it. A 1 by 1 read
  after a triangle: 1508 to 501 us on the Pi 5, 2162 to 163 on Linux
  x86-64, 178 to 77 on Direct3D 12; a swap with nothing drawn 1560 to
  724, 2215 to 65 and 156 to 29. A read of the whole window, and a
  swap after drawing, cost as before.
- Left: on the Mac, in gltest after other cases, glTexImage2D of 256
  by 256 with a triangle and a glFlush is 1.43 to 1.49 of before the
  ring, and 0.73 alone: the GPU falls behind when uploads ride in the
  draw's command buffer (cause not found). Sending each upload at once
  cures that and costs the small pictures; sending large ones at once
  is untried. On the Pi 5, in the guest bench after its 30 cases before,
  glTexImage2D of 256 by 256 then a triangle is 1.32 to 1.38 of before
  the ring and glTexSubImage2D 1.19 to 1.26, and level when run alone;
  unexplained (the extra 250 us a flush is not in the ring's own calls
  or a fence wait). glBitmap of 256 by 256 is 1.06 of before the shared
  texture there, and glCopyPixels of 256 by 256 on the Mac 1.06 and 1.07
  at a load of 7, unsettled. On the Intel GPU of the Linux host a
  read-back swings between 0.1 and 2.5 ms; by its clock, the driver
  seems to raise it only while a program waits (an inference).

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
- **JIT:** on by default in every build that has one (`#if USE_JIT || USE_AARCH64_JIT` in prefs_items.cpp): the AArch64 JIT on Apple silicon and Linux on AArch64, the dyngen JIT on x86 hosts; `jit false` turns it off. See the settings table in AGENTS.md.
- **Shared folder** (2026-12-25): none by default; a VM shares a host
  folder only when its prefs name one with `extfs` (upstream: `/`).
- **x86 hosts** (2026-12-25): SSE3 is required. The OpenGL, RAVE and GPU
  code is compiled for it, and with SSE2 arithmetic on 32-bit hosts; the
  CPU core keeps its own flags. A processor without SSE3 is told so at
  start (`host_cpu_check.h`).
- **Repository** (2026-12-10): GitHub ibraud/SheepRazor, public, with
  Actions off, immutable releases, and rulesets protecting `main` and `v*`
  tags. Release notes list only what changed since the previous tag.
- **Upstream:** nothing is sent upstream before the owner has reviewed it.
