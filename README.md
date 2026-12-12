# Screenshots for the macos86 branch

Pictures for the `macos86` pull request. This branch holds only these
images and this file, and is never merged.

- `paint.png`: `mkgltest.py --paint` on Mac OS 9.0.4, 6 s after it came to
  the front, idle. Left: `GL_SWAP_WAIT=1` (swaps wait for the picture).
  Right: swaps that do not wait, with the late picture merged per pixel.
  The black rectangle, painted after the last swap, stays whole in both.
- `overlay.png`: `mkgltest.py --overlay`, 3 s in, while drawing. The
  rectangle is painted after every swap. Left and right as above.
- `paint-seamless.png`: `--paint` again, in seamless mode, idle. Left and
  right as above. These are the guest's pixels, not the host window's.

The triangle turns 3 degrees a frame, so its angle differs between shots.
The shots were taken with testctl `shot`, cropped to the window, 1:1.
- `paint-merge.png` and `paint-merge-seamless.png`: the same check after
  main (`7f2b46d2`) was merged in, window mode and seamless mode, 6 s in,
  idle. Left: `GL_SWAP_WAIT=1`. Right: early swaps.
