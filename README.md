# chimera-core-renpy8

A core for [Chimera](https://github.com/ToolAssisted-run/chimera), the
frontend for tool-assisted speedruns, that plays games made with
**[Ren'Py](https://www.renpy.org)** 8.x (SDL2 era). It runs Ren'Py 8.5.3
with Python 3.12, SDL2 and Mesa llvmpipe inside Chimera's sandbox and
produces one file, `renpy8.chimeraCore`, that goes in Chimera's `cores`
folder. In Chimera it is the **Ren'Py 8.5** core.

Games of other Ren'Py generations (7.x/6.x with Python 2, and 8.6+ with
SDL3) are refused with a message naming the core they need.

## What you bring

The game's `.zip` as Ren'Py ships it: one top-level folder holding `game/`
(its `.rpyc` scripts, `.rpa` archives, images and sound) beside the engine
and launchers. A zip with `game/` alone at its top is also read. The core
mounts only that `game/` folder as `/game` and ignores the rest of the
archive. The zip is read where it is: it is never copied into the machine,
modified or written to disk. Saves, persistent data and logs live in the
core's memory and are carried by savestates.

## Buttons and settings

- **The keyboard**: every key of a US keyboard under its name; a key types
  the character it would on that keyboard, with Shift. Shift, Ctrl and Alt
  in a frame go down before the other keys and come up after them.
- **The mouse**: Mouse X and Mouse Y give its place in the window (0 to
  65535 across it); its buttons and wheel are events.
- **Settings**: Frame Rate (60 by default), Starting Clock (the date the
  game reads, default 2000-01-01 UTC; movies need the same value),
  Drawing Code (AVX2, the default, or Baseline for identical pictures on
  any computer), Texture Filtering (Linear, the default; Bilinear; or
  Nearest), Anisotropic Filtering (Off, the default, or On), and Renderer:
  `software` (the default; Mesa llvmpipe inside the sandbox, identical
  pictures on every computer) or `opengl-hw` (Ren'Py's OpenGL calls go
  through Chimera's GPU bridge to the computer's graphics driver, much
  faster but not deterministic between computers; it falls back to software
  when Chimera has no bridge or no driver gives a context). Texture
  Filtering and Anisotropic Filtering shape the software renderer's speed
  and picture and do not affect `opengl-hw`.
- **Save data**: Emulator > Export Save Data writes the game's `/user`
  files (saves, persistent); the project's "Save data" slot puts them back
  before the game starts.

## Building and testing

See [docs/BUILDING.md](docs/BUILDING.md) and the design log in
[docs/PLAN.md](docs/PLAN.md).

## Licence

This repository's own code is MIT. The package combines Ren'Py (MIT),
Python (PSF), SDL2/SDL2_image (zlib), Mesa (MIT), LLVM (Apache-2.0 with
the LLVM exception) and the static C libraries built from their sources;
the package carries their licence texts. See `LICENSE` and
`waterbox/package-licenses.json`.
