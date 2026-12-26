#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
# Tests of the NewWorld pseudo-kernel and of the NewWorld machine's sound hardware.
#
# 1. SheepRazor/src/include/pk_wait.h alone (the wait table, blue's watch set
#    and the emulation thread's sleep): under AddressSanitizer, under
#    ThreadSanitizer, and once as a mutant whose sleep tests its flag outside
#    the lock, which the tests must catch.
#    pk_tick.h (the 60 Hz tick's hold), and once as a mutant.
#    pk_active.h (processActiveTime counted on the host's clock, for the
#    9.2.2 installer) on a clock of the test's own, under AddressSanitizer,
#    and as three mutants, each of which one case must catch. Then
#    newworld/pm_active.cpp, the routine that puts its count into
#    GetProcessInformation's answer, around a stand-in Process Manager: each
#    call through it must leave the registers, stack and memory as the call
#    straight to the stand-in does, processActiveTime apart; and once with
#    SS_PM_ACTIVE_HOST=0, which must leave the trap table alone.
# 2. The MP services (pk_mp.h: tasks, queues, semaphores, critical regions,
#    event groups, software interrupts, timers, notifications, IDs, areas
#    and blue's sleep) on a machine of the test's own, with a clock that
#    only the test moves, under AddressSanitizer.
# 3. The sound hardware's DBDMA channel and codec registers
#    (dbdma_channel.h) on command lists of the test's own, the same way.
# 4. The MP calls inside the emulator, with SS_PK_TEST=1, on real time: no
#    ROM, no display and no guest. It takes about 4 seconds, most of it a
#    wait that must not end by itself. Skipped, with a line saying so, when
#    no emulator is built; --bin PATH names one.
set -e
cd "$(dirname "$0")"
src="../../SheepRazor/src"
case "$(uname -s)" in
Darwin) bin="$src/MacOSX/build/Build/Products/Release/SheepRazor.app/Contents/MacOS/SheepRazor" ;;
*) bin="$src/Unix/SheepRazor" ;;
esac
[ "$1" = --bin ] && bin="$2"

out="${TMPDIR:-/tmp}/pk_wait_test"
inc="-I$src/include"
CXX="${CXX:-c++}"
echo "== pk_wait.h: AddressSanitizer"
$CXX -std=c++11 -g -O1 -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -pthread $inc -o "$out-asan" test_pk_wait.cpp
"$out-asan"
echo "== pk_wait.h: ThreadSanitizer"
$CXX -std=c++11 -g -O1 -Wall -fsanitize=thread -pthread $inc -o "$out-tsan" test_pk_wait.cpp
# A host whose address space the sanitizer does not know (a 47-bit AArch64
# kernel) cannot run this leg: say so and go on
if ! "$out-tsan" > "$out-tsan.log" 2>&1; then
	cat "$out-tsan.log"
	grep -q "unsupported VMA range" "$out-tsan.log" || exit 1
	echo "skipped: ThreadSanitizer does not run on this host"
else
	cat "$out-tsan.log"
fi
echo "== pk_wait.h: the mutant (the sleep's flag tested outside the lock)"
$CXX -std=c++11 -g -O1 -Wall -Wno-unused-function -DPK_WAIT_MUTANT=1 -pthread $inc -o "$out-mutant" test_pk_wait.cpp
"$out-mutant"

echo "== pk_tick.h: the 60 Hz tick's hold, against the ROM task's model"
$CXX -std=c++11 -g -O1 -Wall $inc -o "$out-tick" test_pk_tick.cpp
"$out-tick"
echo "== pk_tick.h: the mutant (a one-second hold, as before), which the stall check must catch"
$CXX -std=c++11 -g -O1 -Wall -DPK_TICK_MUTANT_GRACE=1000000 $inc -o "$out-tick-mutant" test_pk_tick.cpp
if "$out-tick-mutant" > "$out-tick-mutant.txt"; then
	echo "mutant passed: the tests miss a one-second stall"; exit 1
fi
grep -q "FAIL: stall" "$out-tick-mutant.txt"
echo "mutant caught"

san="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
echo "== pk_active.h: processActiveTime on the host's clock, on a clock of the test's own"
$CXX -std=c++11 -g -O1 -Wall $san $inc -o "$out-active" test_pk_active.cpp
"$out-active"
# Each mutant must fail the case named: 1 gives the guest's value (the
# installer's stall), 2 rounds down, 3 can give less than the guest's value
for m in "1 phase lock" "2 rounding" "3 never below the guest"; do
	n="${m%% *}"; case_name="${m#* }"
	echo "== pk_active.h: mutant $n, which \"$case_name\" must catch"
	$CXX -std=c++11 -g -O1 -Wall -DPK_ACTIVE_MUTANT=$n $inc -o "$out-active-m$n" test_pk_active.cpp
	if "$out-active-m$n" > "$out-active-m$n.txt"; then
		echo "mutant $n passed"; exit 1
	fi
	grep -q "FAIL: $case_name:" "$out-active-m$n.txt"
	echo "mutant caught"
done

echo "== pm_active.cpp: the routine ahead of _OSDispatch, around a stand-in Process Manager"
$CXX -std=c++11 -g -O1 -Wall $san -Istubs -I../rompatch/stubs $inc -I$src/newworld \
	-o "$out-pm" test_pm_active.cpp $src/newworld/pm_active.cpp
"$out-pm" 2>/dev/null
"$out-pm" off 2>/dev/null
echo "== pk_mp.h: the MP services on a clock of the test's own"
$CXX -std=c++11 -g -O1 -Wall $san $inc -o "$out-mp" test_pk_mp.cpp "$src/newworld/pk_mp.cpp" "$src/newworld/pk_mp_calls.cpp"
"$out-mp"
echo "== dbdma_channel.h: the DBDMA channel and the AWACS codec's registers"
$CXX -std=c++11 -g -O1 -Wall $san $inc -o "$out-dbdma" test_dbdma.cpp "$src/newworld/dbdma_channel.cpp"
"$out-dbdma"

echo "== the MP calls in the emulator (SS_PK_TEST)"
if [ ! -x "$bin" ]; then
	echo "skipped: no emulator at $bin (--bin)"
	exit 0
fi
vm="$(mktemp -d "${TMPDIR:-/tmp}/pkt.XXXXXX")/pkt.sheepvm"
mkdir "$vm"
trap 'rm -rf "$(dirname "$vm")"' EXIT
# An empty folder beside it for the shared folder, which would otherwise be
# the host's root, as in tests/isa/run.sh
share="$(dirname "$vm")/share"
mkdir "$share"
printf 'ramsize 268435456\njit false\nnogui true\nnosound true\nextfs %s\n' "$share" > "$vm/prefs"
# No display or sound device, as tests/isa/run.sh: under WSL an SSH session's
# SDL waits for ever on the desktop's Wayland socket
export SDL_VIDEO_DRIVER="${SDL_VIDEO_DRIVER:-dummy}" SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-dummy}"
SS_PK_TEST=1 "$bin" "$vm" 2>&1 | grep "PK-TEST" | tee "$out-pk.txt"
grep -q "PK-TEST: all tests passed" "$out-pk.txt"
