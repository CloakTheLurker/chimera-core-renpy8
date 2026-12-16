# Building and testing the Ren'Py 8.5 core

## Requirements

- Linux on x86-64 (WSL2 Ubuntu 24.04 works), GCC 13+, Python 3, git, curl,
  patch, binutils, autoconf/automake/libtool, pkg-config.
- cmake, ninja, meson, bison, flex, and Python's `mako` and `packaging`
  for Mesa (`setup-mesa.sh` makes a private venv when they are missing).
  `build-llvm.sh` downloads prebuilt LLVM 18.1.8 archives and extracts the
  conda-forge native archive with Python's `zstandard` module; it makes a
  private venv when that module is missing. Set `CHIMERA_DEPS_DIR` to a
  cache directory to reuse downloads (or `CHIMERA_LLVM_TARBALLS` to a
  directory holding the six LLVM/zstd archives for an offline build: the
  conda-forge llvmdev and llvm-tools packages, the two Alpine llvm18
  packages, the LLVM 18.1.8 source tarball and the zstd 1.5.6 source
  tarball). The guest LLVM step recompiles the 119 red-zone object files
  from the LLVM source (with the guest compiler), which takes several
  minutes on a small machine.
- Cython 3.1.4 and setuptools for `build-renpy.sh` (default lookup:
  `/home/cloak/pytools`; override with `CHIMERA_CYTHON_DIR`).
- A Chimera checkout beside this one with miniBox built: its host library
  (`meson-linux`) and its C++ guest toolchain (`meson-cpp`).
- A Ren'Py 8.5 SDK (`RENPY_SDK=<path>`): `build_runtime.py` takes the
  precompiled `renpy/common` scripts from it (checking their sources and
  digests; stale optional `.rpymc` copies are left out and compiled in
  memory), and `tests/make-test-games.sh` uses it to compile the test
  `.rpyc` files.
- For the frontend test: Chimera built (`chimera-run` and its window).

Use a path without spaces for the repository checkout (for example a
symlink `/home/cloak/core` to this folder); autotools and the linker flags
in the scripts assume that.

## Sources

`extern/renpy` is Ren'Py 8.5.3 (tag `8.5.3.26051504`). It is never built in
or edited: `waterbox/build-renpy.sh` extracts `git archive HEAD` into
`build/renpy-src` and applies `patches/0001-chimera-core.patch`.

## The steps

Run from the repository root with `mb=<chimera>/extern/chimera-common-minibox`:

1. `JOBS=4 waterbox/build-deps.sh native` and
   `JOBS=4 waterbox/build-deps.sh guest -m $mb`: static zlib, libpng,
   libjpeg-turbo (no SIMD), libwebp (no SIMD), FreeType, FriBidi, HarfBuzz,
   SDL2 2.0.20 (patched), SDL2_image 2.6.2, Assimp 5.4.3 (GLTF/STL), and
   FFmpeg 4.3.1 (LGPL, decoders only, no asm/threads).
2. `JOBS=4 waterbox/build-python.sh native` and
   `JOBS=4 waterbox/build-python.sh guest`: CPython 3.12.8 static with the
   stdlib modules Ren'Py needs built in (`Modules/Setup` is marked
   `*static*`; no ssl, ctypes, sqlite, bz2/lzma).
3. `waterbox/build-llvm.sh native` and `waterbox/build-llvm.sh guest -m
   $mb` (both fetch pinned prebuilt LLVM 18.1.8 static libraries), then
   `waterbox/setup-mesa.sh -n` and `waterbox/setup-mesa.sh -m $mb`.
4. `waterbox/build-renpy.sh native -m $mb` and
   `waterbox/build-renpy.sh guest -m $mb`.
5. `RENPY_SDK=<sdk> build/host-python/bin/python3 waterbox/build_runtime.py
   build/host-python build/renpy-src build/deps build/runtime_pak.bin`.
6. `waterbox/make-native-libm.sh $mb`,
   `waterbox/link-core.sh native -m $mb` and
   `waterbox/link-core.sh guest -m $mb`.
7. `RENPY_SDK=<renpy sdk> tests/make-test-games.sh` and
   `waterbox/run-gate.sh -m $mb`.
8. `waterbox/build-package.sh -m $mb -o <out>` (or `-r <chimera>` to
   install into its `build/Cores`).

The package is deterministic: sorted entries, fixed timestamps and pinned
compression; the build script writes `build.json` with the inputs and
prints the package SHA1.

## The tests

Build the test games first; they are generated from sources into
`build/test-games` and never committed:

    RENPY_SDK=<sdk> tests/make-test-games.sh

The core gate compares the native reference with the sandbox core:

    waterbox/run-gate.sh -m $mb

The frontend test runs the package through Chimera's headless runner. Pass
`--package` to name a built package; without it the script builds one.

    RENPY_SDK=<sdk> tests/run-frontend.sh --chimera-root <chimera> -m $mb [--package <path>]

Chimera's own contract checks run against a folder holding the package:

    LD_LIBRARY_PATH=<chimera>/build/dll:<chimera>/build mono <chimera>/build/Chimera.TestPackages.exe <folder>

The last recorded gate counts, package SHA1 and what was not proved are in
`docs/PLAN.md`.

## Layout

- `module/chimera` - the core: `chimera_core.cpp` (exports, input, frame
  handshake, GL readback, audio, Python/Ren'Py startup), `chimera_vfs.cpp`
  (virtual disk, clock, entropy, sniffing, save data), `chimera_wbx.cpp`
  (settings and slots).
- `patches/` - `0001-chimera-core.patch` (Ren'Py) and `sdl2-chimera.diff`.
- `waterbox/` - scripts, package declarations (`waterbox.config`,
  `file_slots.json`, `default_keybinds.json`, `languages/`,
  `package-licenses.json`), harness (`gate-harness.h`, `run-native.c`,
  `run-wbx.c`, `input-names.h`), `build_runtime.py`, `run-gate.sh`.
- `tests/` - the probe source, `make-test-games.sh`, `run-frontend.sh`
  and the project/picture helpers (generated games go to `build/test-games`,
  never committed).
