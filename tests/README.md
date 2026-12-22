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
| `tests/isa/fp_speed.sh` | The scalar FP loop is not under half as fast with the JIT on. | The built emulator. | 7 s |
| `tests/gamepad/run.sh` | The rule for a controller SDL lists twice (`test_twin`); the driver's rules: controls, values, needs, slots, stub layout (`test_model`); the driver against a stand-in InputSprocket (`test_driver`); the guest stubs against this build's layout (`test_stubs.py`). | A C++ compiler, Python 3. | 6 s |
| `tests/tools/run.sh` | The Mac file formats in `tools/common/macfile.py`; `SheepRazor Gamepad.bin`, `Gamepad Probe.bin` and `SRModes.bin` byte for byte; the two ISA checkers' verdicts on a saved dump. | Python 3. | 1 s |
| `tests/seamless/run.sh` | Seamless mode's region and icon code against every captured window tree in `tools/guestwin/fixtures`. | A C++ compiler, Python 3. | 4 s |
| `tests/frame/run.sh` | The frame conversions (`frame_convert.h`) against `SDL_BlitSurface`. `run.sh time` also times both. | A C++ compiler, SDL 3 (`pkg-config sdl3`). | 2 s |
| `tests/opengl/run.sh` | OpenGL's picture copy, texture coordinate generation and lighting arithmetic. | A C++ compiler. | 4 s |
| `tests/rave/run.sh` | The CPU RAVE picture copy (`rave_pixels.h`). `run.sh bench` times it. | A C++ compiler. | 3 s |
| `tests/newworld/run.sh` | The pseudo-kernel's waits and wakes: the wait table alone under AddressSanitizer and ThreadSanitizer, then the MP calls inside the emulator. | A C++ compiler; the built emulator (`--bin PATH`). | 30 s |
| `tests/timer/run.sh` | The Time Manager (`BasiliskII/src/timer.cpp`) with stand-ins, under AddressSanitizer and with freed memory kept. | A C++ compiler. | 2 s |
| `python3 tests/test_fatal_fault_handler.py` | The emulator's handler for a memory fault it cannot skip: diagnostics kept, the right way out. See [README.fatal-fault.md](README.fatal-fault.md). | A C++17 compiler. On macOS it may leave a crash report for its faulting subprocess. | 4 s |
| `tests/fenv/host_fenv_test.cpp` | 64-bit Windows: `ieeefp.hpp`'s `host_fe*` against the C library's fenv. The build command is at the top of the file. | MinGW (x86-64); run on Windows. | not timed here |

Tests that need a guest (AGENTS.md says how): Gamepad Probe with
`GAMEPAD_PROBE=test`, "SheepRazor GL Test" and its variants, "QD Check",
`tools/guestwin/hostcheck.py`.

A new test folder gets a row here.
