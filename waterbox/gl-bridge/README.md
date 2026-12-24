# Ren'Py's guest side of Chimera's GL bridge

These files let the core send Ren'Py's OpenGL calls to the host's graphics
driver when a project picks the `opengl-hw` renderer:

- `gl-names.txt` lists the 198 OpenGL entry points Ren'Py's `renpy.uguu.gl`
  loads through `SDL_GL_GetProcAddress`. All of them are in miniBox's
  `source/gl/gl-entry-points.txt`.
- `gl-bridge-ops.h` and `gl-bridge-guest.cpp` are generated from miniBox's
  `source/gl/gen-gl-bridge.py` using that list and glad's `gl.h`. The
  generator's `glad_gl* = w_gl*` assignments are removed (Ren'Py finds the
  wrappers through `chimera_gl_lookup` instead) and `gl.h` here provides the
  small set of GL types the wrappers need.
- `regenerate.sh <miniBox checkout> <glad gl.h>` regenerates the two generated
  files from the pinned miniBox checkout.

The wrapper keeps the bridge's name marks and mapped-buffer shadows in guest
memory as miniBox expects; `link-core.sh` links it into both flavours and wraps
the OSMesa context entry points so the dummy SDL video driver creates no OSMesa
context while the bridge is active. When no bridge is offered, or a host's
entry-point list is shorter than the guest's, the core uses OSMesa/llvmpipe as
before.
