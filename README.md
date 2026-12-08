# sheepshaver-seamless

A fork of SheepShaver that shows classic Mac OS windows on the host desktop as
individual windows, without an emulator frame or guest desktop.

Status: early. Seamless mode is not implemented yet. See [PLAN.md](PLAN.md).

## Origin

Forked from [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu),
itself a fork of [cebix/macemu](https://github.com/cebix/macemu). The whole
macemu tree is kept, with history, because SheepShaver shares sources with
Basilisk II. The upstream README is in [README.upstream.md](README.upstream.md).

Git remotes used for merging: `upstream` (kanjitalk755) and `cebix`.

## Requirements

- A PowerPC Macintosh ROM and a copy of Mac OS (target: 9.0.4). Neither is
  included, and neither may be added to this repository.
- SDL3, GMP and MPFR.

## Build

### macOS (arm64)

Needs Xcode, and SDL3, GMP and MPFR from Homebrew (`brew install sdl3 gmp mpfr`).
The Xcode project expects Homebrew under `/opt/homebrew`.

```
cd SheepShaver/src/MacOSX
xcodebuild build -project SheepShaver_Xcode8.xcodeproj -scheme SheepShaver \
    -configuration Release ARCHS=arm64 ONLY_ACTIVE_ARCH=YES
```

Other hosts: see [README.upstream.md](README.upstream.md) for now.

## Seamless mode

Set `screen seamless` in the prefs file (macOS for now, Mac OS 9.0.4 guest).
The guest screen takes the size of the main display and its desktop is not
drawn. Every guest window becomes a borderless host window of its own, with
the guest's own title bar and controls, and sits among the windows of other
applications. The guest menu bar replaces the host's while the emulator is
the active application. Clicks elsewhere go to the host. Quit with the
guest's Special > Shut Down.

The guest desktop and its icons are hidden. Ctrl-Shift-Esc or Ctrl-F2 (Ctrl
being the emulator's hotkey modifier) shows the whole guest screen so that
you can reach them, and hides it again. Ctrl-Esc without Shift is the
emulator's emergency quit.

`screen seamless/overlay` is the simpler earlier stage: one transparent
host window carries all guest windows. See [PLAN.md](PLAN.md) for what
works and what does not yet.

Tests: `tests/seamless/run.sh`. `tools/guestwin/guestwin.py` prints the
guest's window tree from a running emulator.

## Scripted testing

Setting `testctl <port>` in the prefs file opens a control channel on
127.0.0.1 for test scripts: mouse, keys and screenshots of the guest screen.
It is off by default. Commands are listed at the top of
`SheepShaver/src/seamless/testctl.cpp`.

## License

GNU General Public License, version 2 or later, as for upstream. See
[LICENSE](LICENSE).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).
