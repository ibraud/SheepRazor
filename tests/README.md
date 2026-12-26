# Tests

Every test folder, what it checks, what it needs and about how long it
takes (on an Apple M-series Mac, 2026-12-21). Each runner exits 0 when
all passes. None needs a ROM, a disk image or a display unless it says so.
Tests that need a guest are described in [AGENTS.md](../AGENTS.md),
under Diagnosis.

| Run | Checks | Needs | Time |
|---|---|---|---|
| `tests/isa/run.sh check` | Every guest instruction's results against `isa/baseline.txt`, on the interpreter and the JIT, alone and inside a block. | The built emulator (`--bin PATH` for another). | 2 s |
| `python3 -I tests/isa/altivec_fp.py [DUMP]` | The AltiVec floating-point results of a dump against a model of the AltiVec manual. | A saved dump, or the built emulator. | 5 s |
| `python3 -I tests/isa/fp_estimate.py [DUMP]` | fres and frsqrte in a dump against the PowerPC manual's bounds. | The same. | 1 s |
| `python3 -I tests/isa/legs.py` | Each JIT leg gives the interpreter's result, case by case, for scalar FP arithmetic, loads, stores and moves (rows an exception hides included). | The built emulator, with a JIT. | 15 s |
| `tests/isa/fp_speed.sh` | The scalar FP loop is not under half as fast with the JIT on. | The built emulator. | 7 s |
| `tests/gamepad/run.sh` | The rule for a controller SDL lists twice (`test_twin`); the driver's rules: controls, values, needs, slots, stub layout (`test_model`); the driver against a stand-in InputSprocket (`test_driver`); the guest stubs against this build's layout (`test_stubs.py`). | A C++ compiler, Python 3. | 6 s |
| `tests/tools/run.sh` | The Mac file formats in `tools/common/macfile.py`; every generated guest file byte for byte (the gamepad driver and probe, `SRModes.bin`, the RAVE plug-in, the OpenGL library, `SRBench.bin` and the GL, QD and DSp test programs); the two ISA checkers' verdicts on a saved dump. Then the guest OpenGL bench (`test_glbench.py`): its program byte for byte, a case or a reason for every name in `tools/gl/functions.txt`, and its result files, medians, spreads and `compare`. | Python 3. | 2 s |
| `tests/seamless/run.sh` | Seamless mode without a guest or host windows: regions and icons against every captured window tree in `tools/guestwin/fixtures`; the window tree read from a memory built by hand (`test_guest`); the hooks' rules (`test_hooks`); the base mask (`test_mask`); the host windows' pieces (`test_pieces`); the test channel's command parsing (`test_testctl`) and its shut-down (`test_channel_exit`); `tools/guestwin/hostcheck.py` on a pretend emulator, with host windows shown and held back (`test_hostcheck.py`). | A C++ compiler, Python 3. | 10 s |
| `tests/frame/run.sh` | The frame conversions (`frame_convert.h`) against `SDL_BlitSurface` (`run.sh time` also times both); the frame compare (`frame_compare.h`), the gamma ramp's table (`gamma_ramp.h`) and the sums of the macOS draw's shader that applies it, the copy into texture memory (`frame_upload.h`), and rows done in bands by several threads and the number of threads for a host's processors (`row_bands.h`). | A C++ compiler, SDL 3 (`pkg-config sdl3`). | 5 s |
| `tests/opengl/run.sh` | OpenGL's picture copy, texture coordinate generation and lighting arithmetic; the matrices (`test_math`), primitive assembly (`test_primitive`) and the whole state machine on a pretend GPU (`test_state`). Then the state machine against the OpenGL 1.2.1 specification, call by call (`test_spec_core`), 3D and compressed textures, the secondary colour and texture levels (`test_gl12`), the texture environments with the combiners of the `texture_env_combine` and `texture_env_dot3` extensions (`test_texenv`, whose cases in `texenv_cases.inc` `gltest` also draws on the host's GPU), and the imaging subset, with pixels worked out by hand (`test_imaging`), all on a software GPU (`soft_gpu.h`). Then the pixel path's calls, and the auxiliary buffers', against what Apple's OpenGL 1.2.4 answered (`test_script`, `apple/*.known.txt`), and the state machine's answers to 13,650 calls against those of Apple's OpenGL 1.2.4 (`test_oracle`, `oracle_exceptions.txt`): the measured answers are not in the tree, and each comparison is skipped unless `GL_APPLE_DIR` names a folder that holds them. Then what the state machine answers of OpenGL 1.0 to 1.2, call by call and name by name, against `coverage.txt` (`test_coverage`). | A C++ compiler; Python 3. | 15 s |
| `tests/rave/run.sh` | RAVE with no emulator or GPU: the picture copy (`rave_pixels.h`), the pixel types (`test_formats`), clip regions (`test_region`), the rasteriser alone (`test_soft`), and the whole engine around a pretend guest against `engine_baseline.txt` and `engine_log_baseline.txt` (`test_engine`). `run.sh bench` times the copy and the draw loop. | A C++ compiler. | 15 s |
| `tests/newworld/run.sh` | The pseudo-kernel and the NewWorld sound hardware: the wait table alone under AddressSanitizer and ThreadSanitizer, the MP services on a clock of the test's own (`test_pk_mp`), the DBDMA channel and codec registers (`test_dbdma`), then the MP calls inside the emulator. | A C++ compiler; the built emulator (`--bin PATH`). | 40 s |
| `tests/gfxaccel/run.sh` | Native QuickDraw's fills, inversions and copies (`nqd_pixels.h`) against a pixel-by-pixel reference, rows past 32767 bytes included. | A C++ compiler. | 5 s |
| `tests/hooks/run.sh` | The tables the core calls the pseudo-kernel, the sound hardware and seamless mode through (`core_hooks.h`): every entry does nothing before a service registers and reaches it after. Runs under AddressSanitizer. | A C++ compiler. | 5 s |
| `tests/hostcpu/run.sh` | The processor check the emulator makes before anything else (`host_cpu_check.h`): the message for faked CPUID bits (no SSE3, no SSE2, no CPUID leaf 1), and that this host passes. | A C++ compiler. | 1 s |
| `tests/rompatch/run.sh` | `PatchROM()` on made-up images of every kind of ROM, against `rompatch/digests.txt`. `run.sh asan` repeats it under AddressSanitizer. | A C++ compiler. | 10 s |
| `tests/jit/run.sh encode` | The AArch64 JIT's instruction words (`a64-encode.h`) against an assembler's. `run.sh emit` (AArch64 hosts) prints a digest of the emitted code, to compare before and after a change. | A C++ compiler; clang or an AArch64 assembler. | 10 s |
| `tests/deps/run.sh` | The include-graph checker (`tools/deps`) on small trees, then the layer rule on this tree, and on macOS each header compiled alone. | Python 3; for the headers, the macOS build's compiler and SDL 3. | 60 s |
| `tests/vmalloc/run.sh` | `vm_bulk.h`, the record of which parts of the one block of guest memory are given out (64-bit Windows); `vm_low.h`, guest memory below 2 GB (Linux on x86-64): the layout on any host, the reservation itself there. | A C++ compiler. | 3 s |
| `tests/spinlock/run.sh` | The spinlock of `Unix/sysdeps.h` under the CPU's special flags: two threads that set, clear and count under it; with `--obj DIR` (x86, a built tree's `obj` folder, `objdump`) also that no store follows an unlock in the dyngen JIT's `op_spcflags_clear` and in `check_spcflags`. | A C++ compiler. | 2 s |
| `tests/fault/run.sh` | What a guest fault does, raised without a guest: an illegal instruction, a taken trap, a load and a store where there is no memory (with each kind of load and store instruction; a load that is stepped over must leave 0), a pseudo-kernel halt and a fault the emulator recovers from. In release mode a line for the first at each place (`fault_sites.h`, also tested alone), then on; in strict mode (`strict true`, `SS_STRICT=1`) the registers, then the process ends abnormally; each override; `ignoreillegal false` and `ignoresegv false`. With the JIT on and off. A build that is strict by default gets the cases the other way round. | The built emulator; a C++ compiler. On macOS each strict case may leave a crash report. | 15 s |
| `tests/timer/run.sh` | The Time Manager (`BasiliskII/src/timer.cpp`): its rules with stand-ins and a clock the test sets, under AddressSanitizer and with freed memory kept; its warnings kept when the process dies; then the host's own time functions and timer thread on the real clock (`quick` shortens that). | A C++ compiler. On Windows an MSYS2 MinGW shell, with `NOASAN=1`. | 12 s |
| `tests/prefs/defaults.sh` | The defaults a VM's prefs get from `prefs_items.cpp` and the Unix and macOS `prefs_unix.cpp`, built as SheepRazor and as Basilisk II build them: with no `extfs` line no folder is shared, read, saved and read again; a named folder is kept. | A C++ compiler. | 3 s |
| `python3 tests/test_fatal_fault_handler.py` | The emulator's handler for a memory fault it cannot skip: diagnostics kept, the right way out. See [README.fatal-fault.md](README.fatal-fault.md). | A C++17 compiler. On macOS it may leave a crash report for its faulting subprocess. | 4 s |
| `tests/sigsegv/run.sh` | Linux x86-64: `sigsegv.cpp`'s handler steps over SSE stores and loads against a page with no access (a load leaves 0 in its register), and an instruction it does not know ends the process with a line that names it (`skip_test.cpp`). Linux AArch64: loads and stores are stepped over, and a load leaves 0 in the general and vector registers it loads into (`skip_test_a64.cpp`). Elsewhere it says it has nothing to test. | A C++ compiler. | 1 s |
| `tests/sigsegv/win64_chain_test.cpp` | 64-bit Windows: a memory fault in code made at run time, or in a function called from it, reaches `sigsegv.cpp`'s handler and is skipped. The build command is at the top of the file. | MinGW (x86-64); run on Windows. | 1 s |
| `tests/fenv/host_fenv_test.cpp` | 64-bit Windows and AArch64 hosts: `ieeefp.hpp`'s `host_fe*` against the C library's fenv. The build commands are at the top of the file. | MinGW (x86-64), run on Windows; a C++ compiler on AArch64. | not timed here |

`tests/boot/run.sh VM_FOLDER COUNT` is the boot check: it needs a ROM
and a disk of yours, boots the guest COUNT times with the JIT on and
off, and exits 0 when every boot reached the Finder and shut down
cleanly (AGENTS.md, "Boot check"; 20 to 40 s a boot). Mac OS 9.2.2's
known shut-down stall is counted apart; `python3 -I
tests/boot/classify.py --self-test` checks the rule that tells it from
other shut-downs that do not end, with no guest (under a second).

Other tests that need a guest (AGENTS.md says how): Gamepad Probe with
`GAMEPAD_PROBE=test`, "SheepRazor GL Test" and its variants, "QD Check",
`tools/guestwin/hostcheck.py`, "SheepRazor TM Test" with `tools/timer/tmread.py`,
"SheepRazor Vector Test" with `tools/vec/vecread.py` (Mac OS 9.1 to 9.2.2),
and `tools/gl/glbench.py check`, which times every OpenGL call in a guest
against `tests/opengl/bench/baseline-KEY.txt` (one file a platform; about
four minutes a boot).

A new test folder gets a row here.
