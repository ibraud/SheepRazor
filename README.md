# Screenshots for the hardcursor branch

Part of SheepRazor. Images for pull request #8 only; this branch is never merged.

Crops of whole guest frames saved by the test channel (`shot`), at 1:1.
A testctl shot holds the guest frame only: a pointer the host draws is
not in it.

- `finder-arrow.png`: the Finder after boot. With
  `hardcursor false` QuickDraw draws the arrow into the frame; with the
  default, `true`, the frame has none and the host draws it.
- `kidpix-stamp.png`: Kid Pix, stamp tool, 256 colours. The guest's
  cursor is blank, so the host hides its pointer; Kid Pix draws the stamp.
- `kidpix-line.png`: Kid Pix, line tool. Its crosshair has pixels that
  invert the screen, so the driver declines it and QuickDraw draws it,
  once.
