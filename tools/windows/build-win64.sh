#!/bin/sh
# Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
#
# Builds SheepRazor.exe for 64-bit Windows (x86_64-w64-mingw32, with the
# dyngen JIT) from this source tree, in a build directory of its own.
#
#   sh tools/windows/build-win64.sh SDL3_PKG BUILD_DIR
#
#   SDL3_PKG    the SDL3 MinGW development package, unpacked (its folder
#               holds x86_64-w64-mingw32/ with lib/pkgconfig/sdl3.pc)
#   BUILD_DIR   a new or empty directory; the tree is copied there, so the
#               source tree is left as it is
#
# Environment: HOST (default x86_64-w64-mingw32), JOBS (make -j, default 4).
#
# It runs where the x86-64 MinGW toolchain is: MSYS2's MINGW64 shell (with
# mingw-w64-x86_64-gcc and mingw-w64-x86_64-binutils), or macOS or Linux
# with the x86_64-w64-mingw32 cross compiler (Homebrew's mingw-w64). The
# result is SheepRazor.exe in BUILD_DIR/SheepRazor/src/Windows, with
# SDL3.dll and the toolchain DLLs it imports copied beside it.
#
# The copy dereferences symbolic links (tar -h), so the files they name are
# what gets built, whatever the host does with links.

set -e

die() { echo "build-win64: $*" >&2; exit 1; }

[ $# -eq 2 ] || die "usage: $0 SDL3_PKG BUILD_DIR"
SDL=$(cd "$1" 2>/dev/null && pwd) || die "no SDL3 package at $1"
mkdir -p "$2" || die "cannot create $2"
BUILD=$(cd "$2" && pwd)
[ -z "$(ls -A "$BUILD")" ] || die "$BUILD is not empty"

HOST=${HOST:-x86_64-w64-mingw32}
JOBS=${JOBS:-4}
root=$(cd "$(dirname "$0")/../.." && pwd)

[ -f "$SDL/$HOST/lib/pkgconfig/sdl3.pc" ] || die "$SDL/$HOST/lib/pkgconfig/sdl3.pc not found"
[ -f "$SDL/$HOST/bin/SDL3.dll" ] || die "$SDL/$HOST/bin/SDL3.dll not found"

if ! CC_PATH=$(command -v "$HOST-gcc"); then
	die "$HOST-gcc is not on PATH (MSYS2: install mingw-w64-x86_64-gcc and use the MINGW64 shell)"
fi
TOOLBIN=$(dirname "$CC_PATH")
PATH="$TOOLBIN:$PATH"
export PATH
if command -v "$HOST-objdump" >/dev/null 2>&1; then OBJDUMP="$HOST-objdump"; else OBJDUMP=objdump; fi

echo "== copying the tree from $root to $BUILD"
(cd "$root" && tar -h --exclude=./.git --exclude=./build -cf - .) | (cd "$BUILD" && tar -xf -)

cd "$BUILD/SheepRazor/src/Windows"

# Built without GTK: aclocal needs a definition of AM_PATH_GTK_2_0 (see
# CLAUDE.md, Build, Windows).
mkdir -p "$BUILD/m4stub"
printf '%s\n' 'AC_DEFUN([AM_PATH_GTK_2_0],[$3])' > "$BUILD/m4stub/gtk-stub.m4"

echo "== autotools"
aclocal -I "$BUILD/m4stub"
autoheader
autoconf

echo "== configure ($HOST, SDL3)"
PKG_CONFIG_LIBDIR="$SDL/$HOST/lib/pkgconfig"
export PKG_CONFIG_LIBDIR
unset PKG_CONFIG_PATH
./configure --host="$HOST" --with-sdl3

echo "== make"
make -j"$JOBS"

exe=SheepRazor.exe
[ -f "$exe" ] || die "make did not produce $exe"

# Beside the executable: SDL3.dll and every DLL it imports that the
# toolchain or SDL package provides, followed through the DLLs copied.
# A cross toolchain keeps its runtime DLLs away from the compiler: Homebrew's
# mingw-w64 has libgcc_s_seh-1.dll in the target's lib folder and
# libwinpthread-1.dll in the bin folder beside it. The compiler says where
# its library folders are.
search="$SDL/$HOST/bin $TOOLBIN"
for d in $("$HOST-gcc" -print-search-dirs | sed -n 's/^libraries: =//p' | tr ':' ' '); do
	[ -d "$d" ] && search="$search $d"
	[ -d "$d/../bin" ] && search="$search $d/../bin"
done
copy_imports() {
	"$OBJDUMP" -p "$1" | awk '/DLL Name:/ {print $3}' | while read -r dll; do
		[ -f "./$dll" ] && continue
		found=
		for d in $search; do
			if [ -f "$d/$dll" ]; then found="$d/$dll"; break; fi
		done
		if [ -n "$found" ]; then
			cp "$found" "./$dll"
			echo "   copied $dll"
			copy_imports "./$dll"
		else
			echo "   not beside the toolchain or SDL, taken as a system DLL: $dll"
		fi
	done
}
echo "== DLLs"
copy_imports "$exe"

echo "== result"
"$OBJDUMP" -f "$exe" | grep 'file format'
"$HOST-gcc" --version | head -1
ls -l "$BUILD/SheepRazor/src/Windows/$exe"
echo "built: $BUILD/SheepRazor/src/Windows/$exe"
