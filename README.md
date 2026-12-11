# Screenshots for the linux-arm64 pull request

Pictures for the pull request's description. This branch holds only
them. It is not for merging.

All are from a Raspberry Pi 5 running Debian 13 (16 KB-page kernel),
with Mac OS 9.0.4 as the guest in window mode at 1024×768.

| File | What it shows |
|---|---|
| `x11-jit-finder.png` | The Finder, JIT on, SDL's X11 driver under Xvfb. The guest screen only. |
| `rave-graphing-calculator.png` | Graphing Calculator 1.1's Surfaces demo through the RAVE plug-in, drawn with Vulkan on the Pi's V3D GPU. |
| `quake3-demo.jpg` | The Quake III Arena demo through the OpenGL library, Vulkan on V3D, JIT on. |
| `wayland-gl-test.png` | The OpenGL test program, the emulator a native Wayland client of a headless labwc. Window and title bar as the compositor drew them. |
| `xwayland-gl-test.png` | The same through XWayland. |
| `slirp-tcpip.png` | The TCP/IP control panel with the address slirp's DHCP gave. |

The X11 picture is the X server's own (`xwd`), cropped to the guest
screen; the Wayland and XWayland ones are the compositor's (`grim`),
cropped to the window; the others were taken with testctl's `shot`.
