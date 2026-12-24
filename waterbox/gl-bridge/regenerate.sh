#!/usr/bin/env bash
# Regenerate Ren'Py's GL bridge wrappers from a miniBox checkout and a glad
# gl.h; see README.md.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mb="${1:-}"
glad="${2:-}"
[ -n "$mb" ] && [ -f "$mb/source/gl/gen-gl-bridge.py" ] && [ -f "$glad" ] || {
	echo "usage: regenerate.sh <miniBox checkout> <glad gl.h>" >&2
	exit 2
}
python3 "$mb/source/gl/gen-gl-bridge.py" "$glad" "$mb/source/gl/gl-entry-points.txt" "$here" --only "$here/gl-names.txt"
rm -f "$here/gl-bridge-host.inc"
python3 - "$here/gl-bridge-guest.cpp" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
out = []
for line in p.read_text().splitlines():
    if line.startswith("\tglad_gl") and " = w_gl" in line:
        continue
    if line == "#include <glad/gl.h>":
        line = '#include "gl.h"'
    out.append(line)
p.write_text("\n".join(out) + "\n")
PY
