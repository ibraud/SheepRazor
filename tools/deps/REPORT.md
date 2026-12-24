# Which way the includes point

Part of SheepRazor. Measured on 2026-12-21 at commit e6de3798 (version
0.3.1, before the clean code pass) on macOS, with
`python3 -I tools/deps/depcheck.py --headers`; `--list modules` and
`--list arrows` give the table and the graph. AGENTS.md, "Dependencies",
describes the rule, the layer map and the allow files.

## Totals

298 source files in 24 modules, 1147 includes between them. Found: 28
upward includes; 3 includes of a .cpp; no ring of headers; one ring of 14
modules, made by the upward includes; 14 includes of SDL, Win32 or Mach
headers below the host layer; 161 (global, using module) pairs; 98
declarations of another module's function in the .cpp that calls it, 18 of
them calling upward (these two counts are approximate); on macOS, 52
headers that compile only after sysdeps.h and 5 that do not even then.

## The module graph

Layer, module, then the modules it includes from, with the number of
includes; `^` marks an include that points up. (`launcher` and `cpu-test`,
layer 6, include only downward.) Pairs that include each other: cpu and
interfaces, cpu and jit-a64, gamepad and sdl, hostlib and sdl, hostlib and
windows, types and unix, types and windows.

```
6 main          -> hostlib(4) sdl(2) unix(2) windows(1) gamepad(1) newworld(2) opengl(1) rave(1) testctl(1) hostif(6) interfaces(46) types(13)
5 sdl           -> hostlib(6) gamepad(1) newworld(1) opengl(1) seamless(2) testctl(1) hostif(3) interfaces(39) types(25)
5 hostlib       -> sdl(1) windows(1) hostif(5) interfaces(17) types(26)
5 unix          -> hostlib(6) sdl(1) interfaces(51) types(40)
5 macosx        -> ^launcher(1) unix(1) interfaces(19) types(14)
5 windows       -> hostlib(1) seamless(1) interfaces(76) types(54)
5 rave-gpu      -> rave(1) interfaces(1) types(2)
5 seamless-host -> seamless(2) interfaces(1) types(2)
4 rave          -> interfaces(6) types(3)
4 opengl        -> rave(1) interfaces(6) types(5)
4 testctl       -> gamepad(1) opengl(1) seamless(2) interfaces(5) types(2)
4 seamless      -> interfaces(4) types(3)
4 gamepad       -> ^sdl(1) interfaces(5) types(2)
4 newworld      -> cpu(1) hostif(1) interfaces(9) types(4)
4 gfxaccel      -> interfaces(2) types(4)
3 core          -> ^sdl(1) ^gamepad(1) ^newworld(7) ^opengl(2) ^rave(1) ^seamless(3) cpu(4) jit-a64(1) hostif(1) interfaces(87) types(34)
3 devices       -> ^macosx(1) ^sdl(1) ^unix(1) ^windows(1) interfaces(61) types(45)
3 cpu           -> jit-a64(2) hostif(3) interfaces(5) types(39)
3 jit-a64       -> cpu(3) interfaces(1) types(2)
2 interfaces    -> ^cpu(1)
1 types         -> ^unix(1) ^windows(1) ^interfaces(4)
```

## Numbers per module

These are the numbers to compare after the merge. A violation is charged
to the module of the file that includes. Fan-in and fan-out count modules;
instability is out / (in + out); `core` and `devices` have fan-in 0 because
their headers are the `interfaces` module. "Globals used" are globals of
other modules; "local decls" are functions of other modules that a .cpp
declares for itself.

| module | layer | files | lines | fan-in | fan-out | instability | upward | host API | incl. cpp | globals used | globals owned | local decls |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| main | 6 | 3 | 3873 | 0 | 12 | 1.00 | 0 | 0 | 0 | 4 | 42 | 9 |
| launcher | 6 | 13 | 1678 | 1 | 2 | 0.67 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu-test | 6 | 1 | 2248 | 0 | 3 | 1.00 | 0 | 0 | 0 | 0 | 10 | 0 |
| sdl | 5 | 10 | 13663 | 6 | 9 | 0.60 | 0 | 0 | 0 | 27 | 3 | 25 |
| hostlib | 5 | 15 | 6634 | 4 | 5 | 0.56 | 0 | 0 | 0 | 6 | 4 | 0 |
| unix | 5 | 29 | 16284 | 4 | 4 | 0.50 | 0 | 0 | 0 | 34 | 6 | 2 |
| macosx | 5 | 16 | 4523 | 1 | 4 | 0.80 | 1 | 0 | 0 | 7 | 0 | 2 |
| windows | 5 | 51 | 15540 | 4 | 4 | 0.50 | 0 | 0 | 0 | 6 | 5 | 0 |
| rave-gpu | 5 | 1 | 807 | 0 | 3 | 1.00 | 0 | 0 | 0 | 0 | 0 | 0 |
| seamless-host | 5 | 1 | 1152 | 0 | 3 | 1.00 | 0 | 0 | 0 | 6 | 0 | 9 |
| rave | 4 | 4 | 1765 | 4 | 2 | 0.33 | 0 | 0 | 0 | 2 | 0 | 0 |
| opengl | 4 | 7 | 6261 | 4 | 3 | 0.43 | 0 | 0 | 0 | 6 | 0 | 0 |
| testctl | 4 | 2 | 866 | 2 | 5 | 0.71 | 0 | 3 | 0 | 15 | 0 | 16 |
| seamless | 4 | 4 | 2208 | 5 | 2 | 0.29 | 0 | 1 | 0 | 2 | 20 | 0 |
| gamepad | 4 | 3 | 2132 | 4 | 3 | 0.43 | 1 | 0 | 0 | 0 | 0 | 0 |
| newworld | 4 | 6 | 3495 | 3 | 4 | 0.57 | 0 | 0 | 0 | 7 | 0 | 1 |
| gfxaccel | 4 | 1 | 601 | 0 | 2 | 1.00 | 0 | 0 | 0 | 1 | 0 | 0 |
| core | 3 | 10 | 14901 | 0 | 11 | 1.00 | 15 | 2 | 0 | 24 | 32 | 8 |
| devices | 3 | 15 | 11727 | 0 | 6 | 1.00 | 4 | 1 | 0 | 1 | 59 | 0 |
| cpu | 3 | 60 | 23885 | 5 | 4 | 0.44 | 0 | 1 | 2 | 7 | 1 | 1 |
| jit-a64 | 3 | 5 | 6953 | 2 | 3 | 0.60 | 0 | 0 | 1 | 5 | 0 | 25 |
| interfaces | 2 | 28 | 2577 | 21 | 1 | 0.05 | 1 | 0 | 0 | 0 | 0 | 0 |
| hostif | 2 | 2 | 321 | 7 | 0 | 0.00 | 0 | 4 | 0 | 0 | 0 | 0 |
| types | 1 | 11 | 3070 | 21 | 3 | 0.12 | 6 | 2 | 0 | 1 | 0 | 0 |

## Worst offenders, ranked

- Upward includes: core 15 (`sheepshaver_glue.cpp` 7, `emul_op.cpp` 3,
  `name_registry.cpp` 2, `video.cpp` 2, `rom_patches.cpp` 1; seven go to
  newworld), types 6, devices 4, then interfaces, gamepad and macosx 1.
- Local declarations: jit-a64 25 (the `sheepshaver_jit_*` helpers of the
  glue), sdl 25, testctl 16 (9 upward), main 9, seamless-host 9, core 8
  (all upward).
- Globals used: unix 34, sdl 27, core 24, testctl 15. Globals owned:
  devices 59 (`audio_*`, `XPRAM`, Ethernet counters), main 42 (`RAMBase`,
  `RAMSize`, `ROMBase`), core 32, seamless 20.

## The smallest change that turns each arrow round

1. **core -> newworld** (7 includes, about 35 calls, `PkActive` 14 times).
   A record of function pointers in a core header (trap, syscall and
   interrupt handlers, ROM patch, reset, the AWACS calls) plus a plain
   `bool active`, filled in by `PkInit`. The interrupt path still tests a flag.
2. **NATIVE_OP -> RaveDispatch, GLDispatch, GamepadDispatch** (3 includes).
   `thunks.h` gains `RegisterNativeService(op, routine)` taking a plain
   record (r3 to r10, r12, r2, r1, f1); `RaveInit`, `GLInit` and
   `GamepadInit` register, and `execute_native_op` looks the routine up.
   One indirect call per guest call: measure with `GL_LOG` counts first.
3. **core -> seamless and OpenGL** (5 includes). `emul_op.cpp` calls four
   `seamless::Guest*` functions, `video.cpp` `GLGammaChanged`, the glue
   `seamless::DebugLog`. Core headers gain reset listeners (`PkGuestReset`
   wants them too), handlers for the three `OP_SEAMLESS_*` selectors and a
   gamma listener. `icon_depth.h` is plain arithmetic: map it to `types`.
4. **interfaces <-> cpu** (`cpu_emulation.h` includes `cpu/vm.hpp`).
   `vm.hpp` includes nothing of the tree and holds the inline guest memory
   access of every hot path. Put no call in between: map `vm.hpp` to
   `interfaces` in `layers.json` (the owner's decision).
5. **gamepad <-> sdl** (`gamepad.cpp` includes `my_sdl.h`). Move the half
   that reads SDL's gamepads to its own file behind `gamepad_twin.h`, and
   map it to the host layer, as `gpu/gpu_sdl.cpp` and `seamless_host.cpp` are.
6. **The 18 upward local declarations** (`video.cpp` 5, the glue 3,
   testctl 9, the pseudo-kernel 1). Declare the functions in `video.h` (or
   a `video_host.h` beside it) and `vm_alloc.h`: the lower layer then owns
   the interface and the host implements it. No code moves.
7. **types -> interfaces.** Three `_defs.h` include `macos_util.h` for
   `FOURCC`; move the macro to a header with no includes. Both `sysdeps.h`
   include the host's `user_strings_*.h`. Upstream files: the owner's call.
8. **Globals.** `screen_base` and `cur_mode` (used by opengl, rave,
   gfxaccel, sdl, unix and testctl) would become one record that `video.h`
   hands out. `RAMBase` and its kin are read inline on hot paths; leave them.

## Headers: a proposal for `SheepRazor/src/include`

52 headers compile only after `sysdeps.h` (33 in `include/`, 13 in
`kpx_cpu/`), because every .cpp includes it first. Nine are ours:
`awacs_dbdma.h`, `gamepad.h`, `opengl.h`, `pseudo_kernel.h`, `rave.h`,
`seamless.h`, `seamless_host.h`, `opengl/gl_context.h`, `rave/rave_gpu.h`.
Add `#include "sysdeps.h"` to each. Of the 5 broken ones, `emul_op.h` also
needs `main.h` and `ether.h` `cpu_emulation.h`. The upstream headers can
stay on the allow list.

## Other things found

- `slirp/` has a `main.h` and a `debug.h` of its own, and Xcode lists
  `../slirp` before `../include`: only its header map picks `include/`'s.
- 8 of the 28 upward includes are inside an `#if` (`--no-conditional`: 20).
- The tool cannot tell a true interface from a header that only sits in
  the right folder. The extern and local-decl passes are regular
  expressions (limits in `deplib/externs.py`).

## After the core hooks (2026-12-22)

The numbers above are the tree at 0.3.1 and after the clean pass. Since
then the core reaches the pseudo-kernel, the NewWorld sound hardware and
seamless mode through tables it owns (`include/core_hooks.h`), and OpenGL
hears of a gamma ramp through a listener; change 1 and most of 6 of the
list above are done.

| kind | clean pass | now |
|---|---|---|
| upward includes | 27 | 16 |
| of those, from the core | 12 | 1 |
| includes of a .cpp | 2 | 2 |
| rings of modules | 1 | 1 |
| host API below the host layer | 14 | 14 |
| globals used across modules | 162 | 162 |
| local declarations | 49 | 37 |
| headers that need `sysdeps.h` first | 48 | 35 |
| headers that do not compile alone at all | 5 | 4 |

What is left in and beside the core: the glue's `my_sdl.h` (the event pump in
`HandleInterrupt`), `native_services.cpp`'s three service headers (until
RAVE, OpenGL and the game controller driver register themselves), and
the local declarations of `vm_reserved_area` and `vm_reserved_at`, which
want a line in `vm_alloc.h`. The ring of modules stays while any upward
include does.
