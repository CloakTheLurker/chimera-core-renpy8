# The Ren'Py 8.5 core: plan and design log

This core runs games made with Ren'Py 8.x (SDL2 era) as one machine,
`renpy8.chimeraCore`: Ren'Py 8.5.3 with Python 3.12, SDL2, Mesa's llvmpipe
OpenGL behind OSMesa, a fixed clock and a disk in memory. It is one engine
for the Python-3, SDL2, GL2 generation of Ren'Py. Ren'Py 7.x/6.x (Python 2)
and 8.6+ (SDL3) are for separate cores; this core sniffs a project's scripts
and archives and refuses games of those generations, naming the core they
need.

## Decisions

- **Engine pin.** The plan asked for Ren'Py 8.5.4, but no 8.5.4 release
  exists upstream: the last 8.5.x tag is 8.5.3.26051504 (15 May 2026),
  which is still the last SDL2 release before 8.6 moved to SDL3. This core
  pins 8.5.3.26051504 and its `script_version` (5003000), with the same
  Ren'Py 8.0-8.5 script compatibility shims Ren'Py itself ships.
- **Other pins.** Python 3.12.8, Cython 3.1.4, SDL2 2.0.20, SDL2_image
  2.6.2, FFmpeg 4.3.1, Mesa 24.0.9, LLVM 18.1.8, FreeType 2.13.3,
  HarfBuzz 8.0.1, FriBidi 1.0.7, libpng 1.6.43, libjpeg-turbo 1.5.3 (no
  SIMD), libwebp 1.3.2 (no SIMD), zlib 1.3.1, Assimp 5.4.3 (GLTF/STL only).
  Pure Python packages needed at startup: six 1.17.0 and ecdsa 0.19.2.
- **A game is a zip.** The project brings the game folder as a `.zip` with
  `game/` at its top (its `.rpyc` scripts, `.rpa` archives, images and
  sound). `/game` is read-only from the descriptor Chimera mounted; the
  zip is never copied into memory. Saves, persistent and logs live in
  `/user` memory and in savestates; `/renpy` and `/py` are read-only.
- **Script generation sniff.** At Init and SuggestSettings the core reads
  every `.rpyc`/`.rpymc`/`.rpa` entry. A `.rpyc` without the `RENPY RPC2`
  header is refused as Ren'Py 7.x/older (`error.renpy_old`). A Python 2
  protocol-2 pickle payload is refused the same way. Ren'Py 8.6 still uses
  script_version 5003000, but its pickled script data adds the
  `expressions` table key (and RPYC_MAGIC changed to 2026-08-05); the core
  sees that marker (or a newer script version) and refuses it with
  `error.renpy_new`, naming the Ren'Py 8.6 core. An archive whose header is
  not RPA-3.0 or RPA-2.0 is refused with `error.rpa_version`. A zip with no
  scripts gets `error.no_scripts`.
- **Clock.** Frames at the Frame Rate setting, each frame exactly
  1/fps of a second. Wall-clock time is the Starting Clock (default
  946684800 = 2000-01-01T00:00:00Z) plus frames, UTC. Python's `time.time`,
  `time.monotonic`, `clock_gettime`, `gettimeofday`, `time` and SDL's
  `SDL_GetTicks` all read this clock through linker `--wrap`s (and SDL's
  pull timers). Entropy is splitmix64 in the machine state; Python's
  `os.urandom` is redirected to the same stream and PYTHONHASHSEED is fixed.
  Ren'Py's interaction loop yields at the end of every frame, including when
  an animation asks for an immediate redraw; at a fixed clock the immediate
  redraw event is not posted (it would spin on the same instant), and a
  timeout deadline equal to the current instant is delivered by the 1 ms SDL
  timer on the next frame rather than posting TIMEEVENT immediately.
- **One cooperative game thread.** Ren'Py runs on a single guest pthread
  in a static CPython 3.12 and static Ren'Py `librenpy.a` (the Cython
  modules are registered in CPython's built-in inittab). The core's
  `FrameAdvance` advances the clock, injects the frame's input and pulls
  SDL timers, then wakes the game thread through a futex handshake; the game
  thread parks in `chimera.frame_yield()` in Ren'Py's event wait when it has
  nothing to do until the next frame. Picture readback (glReadPixels through
  OSMesa) and audio mixing happen on the game thread at the park, so the
  OSMesa context is always current and the native and sandbox paths are the
  same code. No preload, audio-periodic, media-decode, scan or autosave
  threads exist; Ren'Py's work, including FFmpeg decoding when audio is
  mixed or video frames are read, runs in the game's thread.
- **Picture.** Ren'Py's GL2 model renderer draws on Mesa llvmpipe behind
  OSMesa, compiled into the core. The SDL2 dummy video driver is patched to
  create the OSMesa context and expose SDL's GL entry points; the picture
  of every frame is read with glReadPixels into the core's invisible memory
  (1920x1080 capacity), shown or not, and never savestated. Mesa's pinned
  CPU patch and `chimera_llvmpipe_avx2()` implement the Drawing Code
  setting; machine specification 3 is declared.
- **Sound.** Ren'Py's mixer is initialized at 44100 Hz stereo without an
  SDL audio device or audio thread. Each frame the core pulls exactly the
  frame's share of samples from Ren'Py's mixer (`RPS_chimera_mix`), with the
  remainder carried by integer arithmetic at rates where 44100 does not
  divide evenly (735 stereo frames at 60 fps).
- **Disk, logs, saves.** A virtual disk at libc symbol-wrapper level gives
  `/renpy`, `/py` and `/renpy.py` from the compressed `runtime_pak.bin`
  built into the core, `/game` from the mounted zip, and in-memory `/user`,
  `/tmp` and `/renpy` overlay (`/renpy` and `/py` are read-only; Ren'Py's
  common scripts whose SDK precompiled copy does not match are compiled in
  memory and not written back). Logs go to `/dev/null` with the console
  kept; the shader cache is off; `/user/logs` exists empty at power-on and
  directory listings are sorted. Export Save Data exports `/user` files;
  the `savedata` slot seeds them back (individual files or a zip).
- **Input.** All 107 buttons of the shared keyboard/mouse table (US layout:
  every key types its character with Shift, Ctrl and Alt held before the
  frame's keys; mouse buttons and wheel) plus Mouse X and Mouse Y axes (the
  pointer's place in the window, 0..65535). Events are injected through
  SDL's own event queue; every frame is read by the game, so lag frames are
  reported honestly as 0 until a game stops reading.
- **Savestates.** A savestate is the sandbox's guest-memory copy: Python
  heap and GC arenas, the game thread's stack and futex state, SDL, Mesa
  and LLVM/llvmpipe state, the virtual disk, clock, entropy and input are
  all in the state; the picture buffer is the only invisible part. The
  gate proves save+load every frame, a state moved to a new host, rewind,
  and turbo modes.
- **Math.** The native reference links the guest musl libm objects through
  `make-native-libm.sh` and wraps the same libc calls as the sandbox, so
  sin/pow/exp and every picture and sound bit match.

## Build shape

- `extern/renpy` is Ren'Py 8.5.3 at commit 8.5.3.26051504, a submodule-like
  checkout that is never edited: `waterbox/build-renpy.sh` extracts a clean
  copy to `build/renpy-src`, applies `patches/0001-chimera-core.patch`,
  generates Cython C with Cython 3.1.4, and compiles it statically for each
  flavour.
- `patches/sdl2-chimera.diff` patches SDL2 2.0.20's dummy video driver with
  OSMesa and replaces SDL's timer thread with the pull tick and input
  helpers.
- `waterbox/build-llvm.sh` fetches pinned prebuilt LLVM 18.1.8 static
  libraries instead of compiling the sources twice: conda-forge `llvmdev`
  18.1.8 (`default_hddf928d_6`) for the glibc native reference and Alpine
  3.20 `llvm18-static`/`llvm18-dev` 18.1.8-r1 for the musl guest, plus zstd
  1.5.6 compiled statically from source for each flavour without LTO
  (`LLVMSupport`'s compression object names it).
  Both are RTTI on, threads on, assertions off, without CET, and
  `link-core.sh` links only the X86 static libraries. This decision was
  forced by the reference laptop's two cores: building the source twice
  projected to hours before Mesa or tests could run. Alpine's static guest
  libraries were built with the red zone, which miniBox's `check-wbx.sh`
  refuses; `build-llvm.sh` therefore recompiles the 119 affected object
  files from the pinned LLVM source with the guest kit's `-mno-red-zone`
  flags, generating the X86 TableGen headers with llvm-tblgen 18.1.8 from
  conda-forge `llvm-tools`. The Alpine LLVM objects use the thread-local
  `std::__once_callable`/`std::__once_call` form of `std::call_once`, while
  miniBox's guest libstdc++ was built without TLS and uses the global
  `std::__once_functor`; `chimera_core.cpp` defines the TLS slots and wraps
  `__once_proxy` and `__set_once_functor_lock_ptr` so each form is handled
  (the lock pointer, not the functor, identifies an active non-TLS call).
  `setup-mesa.sh` builds
  Mesa 24.0.9 for both flavours; `waterbox/build-deps.sh` builds the
  static C libraries; `waterbox/build-python.sh` builds CPython 3.12.8
  static; `waterbox/build_runtime.py` builds `runtime_pak.bin`;
  `waterbox/link-core.sh` links `run-native` and `core.wbx`.
- Tests: `tests/make-test-games.sh` builds the probe and Ren'Py's tutorial
  zip from sources (`.rpyc` compiled by the pinned Ren'Py SDK); the core gate
  is `waterbox/run-gate.sh`; `tests/run-frontend.sh` runs the package through
  Chimera's headless runner; `waterbox/build-package.sh` checks the package
  is deterministic and prints its SHA1.

## Measured (2026-12-16)

Run on WSL2 Ubuntu 24.04 (x86-64, GCC 13.3.0, binutils 2.42, musl 1.2.0,
miniBox `d675069680e0`, Ren'Py 8.5.3.26051504, Python 3.12.8, Cython 3.1.4,
LLVM 18.1.8, Mesa 24.0.9).

- `waterbox/run-gate.sh -m <miniBox>`: **35 passed, 0 failed**. The probe
  (130 frames, 43 printed lines) and Ren'Py's tutorial (600 frames) match the
  native reference frame by frame in pictures, sound, steps and lines. The
  gate also passes save+load before every frame on the probe and the
  tutorial's first 160 frames, session reload in a new host, turbo-state
  equality at frames 150, 250 and 299, the fixed clock and frame rate,
  stalled host, keyboard and mouse input, save-data export and seeding,
  llvmpipe rendering and Drawing Code Baseline, Ren'Py 7.x and 8.6+ refusal,
  bad-RPA refusal and missing or non-zip game refusal.
- `tests/run-frontend.sh --chimera-root <chimera>`: **3 ok, 0 failed,
  0 skipped**. Three hundred frames from a movie made into a project and
  the same movie in a hand-written project reach the native reference's
  last picture pixel for pixel. Turbo states at frames 150, 250 and 299 of
  the project are the same bytes drawn or not.
- `waterbox/build-package.sh`: `renpy8.chimeraCore`, 57,953,245 bytes,
  SHA1 `e2cfa6b9196166f9db409abd2c0a883a39ca64db`. The package script wrote
  the zip twice and compared the two SHA1s; `check-wbx.sh` reported the
  guest clean (PT_TLS declared, no TLS symbols, no `%fs` accesses, nothing
  below rsp). The build recorded `version` `unversioned+local` because it
  was made before this checkout's local git repository was initialized;
  rebuilding now stamps the commit.

Not yet proved:

- Chimera's package contract checks (`Chimera.TestPackages.exe`) have no
  recorded result yet.
- The frontend run is Linux and headless only. The package has not been
  run on Windows, in Chimera's window, or through the keybind-adoption check.
- Only the synthetic probe and Ren'Py's tutorial have been played; no real
  Ren'Py game has been tried.
- The repository has its local initial commit and submodule manifest; it
  has no remote CI workflow yet, and the package is not published.
