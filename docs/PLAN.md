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
- **A game is a zip.** The project brings the game's `.zip` as released
  by Ren'Py: one top-level folder holding `game/` (its `.rpyc` scripts,
  `.rpa` archives, images and sound) beside the engine and launchers, or
  `game/` alone at its top. The core finds that `game/` folder in the
  central directory, mounts only its entries as `/game` from the descriptor
  Chimera mounted, and ignores the engine and other files in the archive.
  Reads come from the zip; writes under `/game` are kept in memory nodes
  over it so the zip is never copied into memory, modified or extracted.
  Saves, persistent and logs live in `/user` memory and in savestates;
  `/py` is read-only and `/renpy` is overlaid in memory as well.
- **Script generation sniff.** At Init and SuggestSettings the core reads
  every `.rpyc`/`.rpymc`/`.rpa` entry. A `.rpyc` without the `RENPY RPC2`
  header is refused as Ren'Py 7.x/older (`error.renpy_old`). A Python 2
  protocol-2 pickle payload is refused the same way, but Ren'Py 8.0-8.4
  also wrote Python 3 protocol-2 payloads (BINUNICODE keys); only Python 2
  string opcodes (BINSTRING/SHORT_BINSTRING/STRING) mark a payload old, as
  `payload_is_python2` walks the protocol-2 opcodes. The test games include
  a probe compiled with protocol 2 to keep that boundary covered. Ren'Py
  8.6 still uses script_version 5003000, but its pickled script data adds the
  `expressions` table key (and RPYC_MAGIC changed to 2026-08-05); the core
  sees that marker (or a newer script version) and refuses it with
  `error.renpy_new`, naming the Ren'Py 8.6 core. An archive whose header is
  not RPA-3.0 or RPA-2.0 is refused with `error.rpa_version`. A zip with no
  scripts gets `error.no_scripts`.
- **Older 8.x games.** Real Ren'Py 8.3 games use APIs that 8.5 dropped or
  tightened: the Ren'Py patch keeps `renpy.loader.cleardirfiles()` as a
  compatibility function (clearing the cached file lists), and SDL2's dummy
  video driver falls back to a plain window when the driver has no window
  shaper (Snoot Game's transparent presplash asks for a shaped window).
  SDL2_image is built with WebP on both flavours; the CMake libraries install
  their archives into `prefix/lib` (`CMAKE_INSTALL_LIBDIR=lib`) so later
  configure checks find them.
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
  setting. The project's Texture Filtering setting chooses Linear (the
  default, the game's own linear filters and mipmaps), Bilinear (linear
  without mipmaps) or Nearest (no filters or mipmaps); its Anisotropic
  Filtering setting chooses Off (the default) or On (llvmpipe advertises
  up to 16x). These reach llvmpipe through weak hooks (`mesa-patches/0004`):
  Off keeps isotropic filtering because Ren'Py asks for the maximum
  anisotropy on every texture and llvmpipe's one-CPU elliptical filter
  costs several times the rest of a frame; On enables that sharper filter
  at several times the software cost. The default is deterministic and
  matches the previous isotropic pictures. Machine specification 3 is
  declared.
- **Hardware renderer.** The project's Renderer setting offers `software`
  (the default, llvmpipe as above) and `opengl-hw`: when Chimera offers the
  GPU bridge, `SetGpuBridge` installs Ren'Py's 198 generated GL wrappers
  (`waterbox/gl-bridge`) and the core wraps the OSMesa context entry points
  so SDL's dummy driver creates no OSMesa context; Ren'Py's calls run on
  Chimera's compatibility-profile host context (Ren'Py's GLSL 1.20 needs
  it). The host surfaceless context has no default framebuffer, so the core
  creates a 1920x1080 RGBA8/depth-stencil framebuffer, redirects buffer 0
  to it, and reads the picture back from it. The GPU session is explicitly
  non-deterministic (Chimera's `GpuRenderer` convention); if the bridge is
  absent or a driver gives no context the core falls back to software. A
  same-session or external savestate load renews the host context; the
  core's `StateLoaded()` sets an invisible flag and Ren'Py's interaction
  loop calls `chimera.take_gl_rebuild()`, remakes the screen framebuffer
  and runs Ren'Py's `kill_textures()`/`display_reset` path so textures,
  shaders and FBOs are rebuilt from the restored scene. The `opengl-hw`
  renderer's settings drop the deterministic promise; movies recorded on
  one GPU driver are not portable to another.
- **Sound.** Ren'Py's mixer is initialized at 44100 Hz stereo without an
  SDL audio device or audio thread. Each frame the core pulls exactly the
  frame's share of samples from Ren'Py's mixer (`RPS_chimera_mix`), with the
  remainder carried by integer arithmetic at rates where 44100 does not
  divide evenly (735 stereo frames at 60 fps).
- **Disk, logs, saves.** A virtual disk at libc symbol-wrapper level gives
  `/renpy`, `/py` and `/renpy.py` from the compressed `runtime_pak.bin`
  built into the core (the Python standard library, six/ecdsa and Ren'Py's
  pure Python modules stored as `.pyc`), `/game` from the mounted zip, and
  in-memory `/user`, `/tmp`, a `/renpy` overlay and a `/game` overlay
  (`/py` is read-only; a write to a zip file copies it into a memory node
  first, and unlink/rename hide or replace zip entries with whiteouts;
  Ren'Py's common scripts whose SDK precompiled copy does not match are
  compiled in memory and not written back). Compressed game
  entries are inflated in chunks; a `.rpa` generation check streams only
  the header, and a `.rpyc` check inspects the slot Ren'Py would load.
  Logs go to
  `/dev/null` with the console kept; the shader cache is off; `/user/logs`
  exists empty at power-on and directory listings are sorted. Export Save
  Data exports `/user` files; the `savedata` slot seeds them back
  (individual files or a zip).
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
- `waterbox/gl-bridge/` holds the generated guest wrappers for Ren'Py's GL
  calls (from miniBox's `gen-gl-bridge.py` and `gl-names.txt`), compiled
  into both core flavours. `link-core.sh` wraps `OSMesaCreateContextAttribs`,
  `OSMesaMakeCurrent`, `OSMesaDestroyContext` and `OSMesaGetProcAddress` so
  the same SDL2 dummy driver serves OSMesa by default and the bridge when
  the project chooses `opengl-hw`. `patches/0001-chimera-core.patch` adds
  the interaction-loop rebuild hook after a GPU savestate load.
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
  Mesa 24.0.9 for both flavours with its llvmpipe capabilities pinned
  (anisotropic filtering and texture filters through the core's settings
  hooks, one CPU, AVX2 only through the Drawing Code setting), built with
  NDEBUG so its assertions are compiled out and with the SSE2 tile-clear
  and readback swizzle helpers (patches 0005 and 0006);
  `waterbox/build-deps.sh` builds the
  static C libraries; `waterbox/build-python.sh` builds CPython 3.12.8
  static; `waterbox/build_runtime.py` builds `runtime_pak.bin`, compiling
  the standard library and Ren'Py's pure Python modules to bytecode as well
  as packing the common scripts and assets; `waterbox/link-core.sh` links
  `run-native` and `core.wbx`.
- Tests: `tests/make-test-games.sh` builds the probe and Ren'Py's tutorial
  zip from sources (`.rpyc` compiled by the pinned Ren'Py SDK); the core gate
  is `waterbox/run-gate.sh`; `tests/run-frontend.sh` runs the package through
  Chimera's headless runner; `waterbox/build-package.sh` checks the package
  is deterministic and prints its SHA1.

## Measured (2026-12-18, updated 2026-12-24)

Run on Fedora Linux 45 (x86-64, GCC 16.2.1, binutils 2.47.20260726, musl
1.2.0, miniBox `3a483f31a58f`, Ren'Py 8.5.3.26051504, Python 3.12.8,
Cython 3.1.4, LLVM 18.1.8, Mesa 24.0.9). The gate, frontend and package
checks below were rerun on 2026-12-24 with Mesa patches 0004-0006 and
NDEBUG, the optional hardware renderer, Ren'Py's pure Python modules stored
as bytecode, the large-game startup archive and script checks, the
software texture filtering settings, the mouse alignment fix, and the
`/game` write overlay.

- `waterbox/run-gate.sh -m <miniBox>`: **53 passed, 0 failed**. The probe
  (130 frames, 43 printed lines), the probe changing its resolution at
  runtime (1600x900) and Ren'Py's tutorial (600 frames) match the native
  reference frame by frame in pictures, sound, steps and lines. The resize
  leg checks that Mouse X 60000 / Mouse Y 50000 lands at virtual 1171,548
  after the change (drawable 1600x900) and the readback picture is 1600x900.
  The probe also saves a PNG with `pygame.image.save` in
  `/game/drawings`, reads it back and lists it through Ren'Py's loader,
  while the mounted `game.zip` stays byte-identical. The gate also passes
  save+load before every frame on the probe and the
  tutorial's first 160 frames, session reload in a new host, turbo-state
  equality at frames 150, 250 and 299, the fixed clock and frame rate,
  stalled host, keyboard and mouse input, save-data export and seeding,
  llvmpipe rendering and Drawing Code Baseline, Texture Filtering Nearest
  and Bilinear and Anisotropic Filtering On (native = sandbox, and Nearest
  and On change the picture), Ren'Py 7.x and 8.6+ refusal,
  bad-RPA refusal and missing or non-zip game refusal. The new protocol-2
  probe also runs in both builds and matches them, while the Python 2
  protocol-2 fixture is still refused as Ren'Py 7.x. A released-game-shaped
  zip with a top-level wrapper folder (`ProbeGame-1.0/game/...` plus engine
  files beside it) also runs in both builds and matches; its outside
  `.rpyc` is not mounted.
- `tests/run-frontend.sh --chimera-root <chimera>`: **3 ok, 0 failed,
  0 skipped**. Three hundred frames from a movie made into a project and
  the same movie in a hand-written project reach the native reference's
  last picture pixel for pixel. Turbo states at frames 150, 250 and 299 of
  the project are the same bytes drawn or not.
- `waterbox/build-package.sh`: `renpy8.chimeraCore`, 59,837,555 bytes,
  SHA1 `e570d24d04ffcf877015334cc645f17cd7a9e5ed`. The package script wrote
  the zip twice and compared the two SHA1s; `check-wbx.sh` reported the
  guest clean (PT_TLS declared, no TLS symbols, no `%fs` accesses, nothing
  below rsp). The build recorded `version` `ddd0a3a334d6+local` from clean
  commit `ddd0a3a334d62de8555de4b8459ab9109a396054` (the `/game` write
  overlay, on top of the mouse alignment fix and default mouse-axis
  bindings, Mesa NDEBUG and SSE2 fast paths, the software filtering
  settings, large-game startup checks, Ren'Py's pure Python modules as
  bytecode, Mesa patch 0004 and the hardware renderer). Chimera's
  `test_package` contract checks on the package: `all ok`.
- **Mouse alignment at a custom resolution.** Ren'Py's GL2 renderer asks
  SDL for the physical window size and maps mouse events from it to virtual
  coordinates, while the core maps Mouse X/Y against the drawable size. The
  SDL2 dummy driver kept the OSMesa drawable at the context's first size,
  so after the game changed resolution (for example `set_physical_size`
  from 1280x720 to 1600x900) Ren'Py read a 1600x900 window while the
  drawable stayed 1280x720: Mouse X 60000 / Mouse Y 50000 reported virtual
  936,439 instead of 1171,548. The driver now resizes the OSMesa buffer with
  the SDL window (and returns the window's drawable size), and
  `default_keybinds.json` binds Mouse X/Y to WMouse X/Y with Mult 1 and
  Deadzone 0 so the absolute pointer drives them linearly. The gate's
  resized probe matches native and sandbox and reports virtual 1171,548; a
  rerecord run (save+load before every frame, 30 frames) matched the
  straight run. The probe was stopped at 1600x900 readback with no empty
  frame.
- **Writes in `/game`.** WaniGame saves each canvas with
  `pygame.image.save` as `/game/drawings/Drawing_<time>_<seed>_<n>.png`
  and reads it back with `open`; with `/game` read-only it stopped with
  `renpy.pygame.error.error: Couldn't open /game/drawings/...png`. The
  virtual disk now keeps those writes in memory nodes over the mounted
  zip (new files and directories, copy-on-write replaces of zip files, and
  whiteouts for unlink/rename), so the archive stays byte-identical.
  Verified with the probe's PNG save/read/loader listing in native and
  sandbox, and manually with copy-on-write, rename, unlink and mkdir
  operations matching in both builds; the mounted zip's SHA1 did not
  change.
- **Rendering speed (`mesa-patches/0004`).** Measured with a local native
  timing harness linked from the same core, Ren'Py and Mesa objects (100
  frames after `Init`, drawing on, on this laptop at about 1.5 GHz):
  before the patch, every redraw on the probe took about 161 ms and Snoot
  Game's median redraw frame was 145 ms; Wani's mean frame was 106 ms and
  Date Ariane's and Ren'Py's tutorial redraw frames were 172-225 ms. With
  llvmpipe reporting no anisotropic filtering (so Ren'Py keeps isotropic
  filtering), probe redraws are 37-38 ms, Snoot's median redraw is 37 ms,
  Wani's mean is 29 ms (median 37 ms), and Date Ariane/tutorial redraw
  frames are 38-41 ms: about four times faster, 26-34 fps instead of 6-10
  fps in the probe and Snoot/Wani. Frames where Ren'Py does not redraw stay
  about 1.4 ms. This rendering change leaves startup time unchanged; the
  gate still matches native and sandbox pictures, sound and lines bit for
  bit.
- **Software filtering settings (`mesa-patches/0004`).** A local native
  timing harness linked from the same core, Ren'Py and Mesa objects (100
  frames on the probe after 10 warm-up frames, three runs each) measured
  Linear/Anisotropic Off at 39.50 ms a frame (39.05-40.56), Bilinear at
  30.12 ms (1.31x faster), Nearest at 23.85 ms (1.66x faster), and
  Anisotropic On at 165.74 ms (4.2x slower). On a test image (a 512x512
  checker drawn at zoom 0.25), Bilinear differed from Linear in 627 of
  230,400 pixels (max 64/255) and Nearest in 61,349 (max 180); with the
  checker rotated 30 degrees at zoom 0.5, Anisotropic On differed from Off
  in 66,238 pixels (max 174). Bilinear leaves the probe's 1:1 pictures
  unchanged because it has no minified texture, and the default Linear/Off
  output matched the previous binary on the probe and Date Ariane. The
  gate checks Nearest, Bilinear and On for native = sandbox and that
  Nearest and On change the probe picture.
- **Startup bytecode (`build_runtime.py`).** Measured with the native
  reference and the same source tree, SDK and runtime contents, one frame
  per run of the probe, alternating old/new order: with Ren'Py's pure
  Python modules as source, four runs took 2.92, 2.68, 2.65 and 2.67 s
  (mean 2.73 s, median 2.67 s); as `.pyc`, 2.07, 2.09, 2.11 and 2.10 s
  (mean 2.09 s, median 2.10 s), about 0.64 s (23%) less startup time. The
  runtime archive grew from 7,809,886 to 8,505,182 bytes (1,059 entries
  each), and the package grew by 689,713 bytes. Snoot Game's one-frame
  startup is dominated by opening its 268 MB zip and varied widely
  (about 10.5-18 s) in both variants, so it did not give a stable ratio.
- **Large-game startup (`chimera_vfs.cpp`).** Native-reference one-frame
  runs of local game archives read in place (original archives linked into
  temporary project directories and never modified), alternating old and
  new binaries three times each. Date Ariane 2 demo (266 MB `.rpa`
  compressed inside the 298 MB game zip, 15 `.rpyc`): 7.45 s to 6.12 s mean
  (17.8% less), peak RSS 825,768 KB to 635,108 KB. Strip Crazy Eights 2.0
  (140 MB `.rpa`, 4 `.rpyc`): 4.57 s to 3.77 s mean (17.4% less), RSS
  587,028 KB to 462,124 KB. Snoot Game (430 `.rpyc`, 268 MB zip): 10.19 s
  to 9.71 s mean (4.7% less). Probe: 2.04 s to 2.04 s. The final
  video/tail hashes matched before and after on all four. The `.rpa` check
  now inflates only the 40-byte header, `.rpyc` checks the slot Ren'Py
  would load (slot 2, else slot 1), marker searches use memchr on the
  first pattern byte, and the payload buffer is reused; `zip_read_entry`
  streams input chunks instead of allocating the compressed entry too.
- **Mesa/llvmpipe compiler and fast-path assessment.** Probe software
  frame times with the native timing harness (200 frames after warm-up,
  three alternating runs): the original Mesa (O2, assertions enabled)
  39.76 ms a frame; O2 with `b_ndebug=true` 36.21 ms (8.9% faster); and
  with NDEBUG plus the SSE2 tile clear, RGBA-to-BGRA readback swizzle and
  core row flip 35.47 ms (10.8% faster than the original, 1.12x). Sampling
  showed the assertions called `llvmpipe_get_format_alignment` per 4x4
  block; the SSE2 clear and readback kept the bytes written identical.
  Mesa `-O3` with NDEBUG measured 36.29 ms, no gain over O2's 36.26 ms
  and a 201.4 MB native bench binary against 187.1 MB. LTO with NDEBUG
  measured 37.71 ms against 38.04 ms (about 0.9%, within noise) in two
  alternating runs, with 84 s compile and 134 s final link instead of a
  208 s compile and 10 s link. LLVM shader codegen `Aggressive` measured
  35.52 ms against 35.57 ms (no gain), and `GALLIVM_PERF` flags had no
  consistent gain while changing filtering; neither was adopted. The
  adopted default pictures matched before and after on the probe, Date
  Ariane and the minified/rotated test, and the final gate and frontend
  checks passed.
- **Hardware renderer (`opengl-hw`, GPU bridge).** Measured through
  Chimera's `chimera-run` on the same laptop with the host's Mesa 26.3.2 on
  AMD Radeon Vega 10 Graphics (radeonsi, compatibility profile 4.6):
  subtracting the one-frame startup run, the probe's 299 frames cost 40.1
  ms per frame in software and 7.2 ms per frame with `opengl-hw` (5.6x);
  Snoot Game's 249 frames cost 39.0 ms per frame in software and 10.2 ms
  per frame with `opengl-hw` (3.8x). Frame 299 of the probe differs from
  software in 265 of 921,600 pixels, every one by 1/255; Snoot Game's
  60-frame screenshot differs from software in 880 of 1,700,742 pixels by
  1/255. The renderer string is `AMD Radeon Vega 10 Graphics (radeonsi,
  raven, ACO, DRM 3.64) / 4.6 (Compatibility Profile) Mesa 26.3.2`. A
  state saved at probe frame 10 and loaded in a new process with `--gpu`,
  advanced one frame, matched the straight run's frame 11 pixel for pixel;
  `--gpu --check-turbo-states 150,250,299` reported all three states the
  same (four runs of 299 frames in 7.66 s). Without Chimera's bridge or a
  driver context the core falls back to software.
- **Window frontend.** The final package (`3e408aaa...`, version
  `ec3fc5a66c43+local`) was installed in Chimera build `3422b18d5109`'s
  `cores` folder and opened in the Qt window through its MCP server on
  Xwayland (`QT_QPA_PLATFORM=xcb`). The probe project at frame 100 showed
  the same picture in software and `opengl-hw` except 2,827 of 230,400
  downscaled pixels by 1/255; playing for two seconds measured 12.87 fps in
  software and 51.41 fps with `opengl-hw` (log: `chimera gl: 4.6
  (Compatibility Profile) Mesa 26.3.2 on AMD Radeon Vega 10 Graphics
  ... compatibility profile`). Seeking 100 -> 250 -> 100 in the window with
  `opengl-hw` gave a pixel-identical frame 100 after the backward load. Snoot
  Game opened at 1739x978 and played at 17.82 fps in software and 51.34 fps
  with `opengl-hw`; its frame 100 differed between the two renderers in 369
  of 188,754 downscaled pixels by 1/255, and seeking 100 -> 210 -> 100 with
  `opengl-hw` again gave a pixel-identical frame. No core stopped and no
  GL error was logged.
- **Real games in Chimera's window** (`chimera-mode: window`, Chimera build
  `3422b18d5109`, the package from commit `21b6b55` before the optional GPU
  renderer, through its MCP server): the four game
  `.zip` archives in `tests/games-local` were opened where they lie (linked
  beside project files, never repacked, modified or extracted; their SHA1s
  are the same before and after). Date Ariane 2 Demo (Ren'Py 8.3.6) main
  menu, Start click and resolution dialog (2560x1440 virtual scaled to
  1739x978); Strip Crazy Eights 2.0 (Ren'Py 8.5.2) main menu, Start and
  disclaimer with "I understand"; Snoot Game Patch 14 (Ren'Py 8.3.7)
  presplash, language picker, main menu, Start and "January sixth"
  dialogue; and I Wani Hug That Gator DEMO 1.10.2 (Ren'Py 8.3.7) presplash,
  language picker, main menu, Start and "September fou" dialogue. In Date
  Ariane a branch saved at frame 380 and loaded back after seeking to frame
  600 gave the identical picture. Snoot Game also matched native and sandbox
  over 120 frames with language selection input. The fifth local archive
  is `SnootGame-Patch14-MunichAgreement-linux.tar.bz2`, the same Ren'Py
  8.3.7 game as the Windows zip, not a zip; it was left untouched. The local
  archives stay ignored and uncommitted.
- Fixed for those games: a released zip with one top-level wrapper folder
  is read in place, mounting `<top>/game/` as `/game` and ignoring engine
  and launcher files beside it; Python 3 protocol-2 scripts from Ren'Py
  8.0-8.4 are no longer refused as Python 2 (`payload_is_python2` walks the
  opcodes); `renpy.loader.cleardirfiles()` is kept for Wani's gallery init;
  the SDL2 dummy driver accepts a shaped presplash window as a plain one;
  SDL2_image finds libwebp on both flavours (CMake libraries install into
  `lib`).
  Build portability on GCC 16/Fedora 45 includes `-isystem` guest C++ header
  dirs, `-include cstdint` for the LLVM red-zone rebuild, Mesa's system C11
  threads (`mesa-patches/0003`), SDL's musl iconv cast and M4 lookup.

Not yet proved:

- Chimera's package contract checks on a Windows test host
  (`Chimera.TestPackages.exe`) have no recorded result yet; the Linux
  `test_package` binary reports `all ok` on the final package.
- The window run is Linux only. The package has not been run on Windows or
  macOS, or through the keybind-adoption check. Startup time was measured
  on the native reference; the sandbox package's startup was checked only
  functionally by the gate and frontend, and the large-game timings stop
  after one frame rather than playing through the games. The two new
  software filtering settings were tested through the native/sandbox gate
  and native test images, not clicked through in a window frontend. The
  mouse-axis alignment after a resolution change and the new default
  Mouse X/Y bindings were checked by the native/sandbox resized-probe gate
  and Chimera's package contract test, not clicked through in a Qt window.
  The `/game` overlay was checked by the probe's `pygame.image.save`,
  read-back and loader listing and manual copy-on-write, rename, unlink and
  mkdir runs in native and sandbox, not by playing WaniGame through to the
  Chapter 3 drawing screen. The `-O3`, LTO, JIT `Aggressive` and
  `GALLIVM_PERF` trials were measured on
  the native probe harness only; the adopted NDEBUG and SSE2 paths were
  checked in the sandbox by the gate and frontend but not timed there
  separately.
- The real games were played through startup, menus, first dialogue and
  input/savestate checks, not complete playthroughs; Ren'Py's tutorial and
  the probe cover the frame-by-frame native/sandbox equivalence.
- The repository has its local initial commit and submodule manifest; it
  has no remote CI workflow yet, and the package is not published.
- The `opengl-hw` hardware renderer was checked through Chimera's headless
  runner and its Qt window frontend (driven through the MCP server) on one
  Linux machine with an AMD radeonsi driver (Mesa 26.3.2), not on Windows,
  macOS or another GPU driver. GPU pictures and movies are explicitly not
  deterministic; software remains the default and the deterministic gate
  and frontend checks run in software.
