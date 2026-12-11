# Screenshots for the windows11 pull request

Images only. This branch is never merged.

All were taken on Windows 11, with Mac OS 9.0.4 as the guest. They are
cropped to the emulator's own windows. Where the desktop showed through at a
shaped window's corners, the pixels are transparent.

- `window-mode.png`: the guest in window mode (`screen win/1024/768`),
  saved with the testctl `shot` command.
- `strip-after.png`: seamless mode. The Control Strip is its own shaped host
  window. Shown at 2x.
- `folder-window.png`: seamless mode. A Finder window is a host window.
- `menubar-left.png`, `menubar-right.png`: seamless mode. The guest menu
  bar on the overlay window, with activation simulated by testctl
  `debug active on`. Shown at 2x.
