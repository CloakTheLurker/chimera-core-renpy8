#!/usr/bin/env bash
# Builds the test projects the gate runs (into build/test-games, never
# committed): Ren'Py's own tutorial game (from extern/renpy/tutorial), this
# repository's probe (tests/probe), and a copy of the probe that changes its
# window resolution at runtime, each as a zip whose top-level folder is
# game/ with compiled .rpyc files. The probe's picture and sound are packed in
# its own RPA-3.0 archive (game/probe.rpa); it saves a drawing under
# /game/drawings during its run.
#
# Usage: make-test-games.sh
#   RENPY_SDK=<path>   a Ren'Py 8.5 SDK, whose renpy.sh compiles the scripts
#                      (required: the engine's .rpyc writer is its own)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
sdk="${RENPY_SDK:-}"
[ -n "$sdk" ] && [ -x "$sdk/renpy.sh" ] || { echo "make-test-games: set RENPY_SDK to a Ren'Py 8.5 SDK directory" >&2; exit 2; }
out="${TEST_GAMES_DIR:-$root/build/test-games}"
rm -rf "$out"
mkdir -p "$out"

compile_project() { # compile_project <project dir>
	local dir="$1"
	( cd "$sdk" && ./renpy.sh "$dir" compile ) > "$out/compile.log" 2>&1 || {
		tail -20 "$out/compile.log" >&2
		echo "make-test-games: compiling $dir failed" >&2
		exit 1
	}
}

zip_game() { # zip_game <src project dir> <zip> [keep source files]
	local dir="$1" zip="$2" keep="${3:-0}"
	python3 - "$dir" "$zip" "$keep" <<'PYZ'
import os, sys, zipfile
proj, zpath, keep = sys.argv[1], sys.argv[2], sys.argv[3] == "1"
game = os.path.join(proj, "game")
skip_dirs = {"saves", "cache", "__pycache__"}
files = []
for root, dirs, names in os.walk(game):
	dirs[:] = sorted(d for d in dirs if d not in skip_dirs)
	for n in sorted(names):
		if n in ("log.txt", "traceback.txt", "errors.txt"):
			continue
		if not keep and n.endswith((".rpy", ".rpym", "_ren.py")):
			# shipped games carry the compiled .rpyc/.rpymc
			base = os.path.join(root, n[:-7] + ".rpyc") if n.endswith("_ren.py") else os.path.join(root, n + "c")
			if os.path.exists(os.path.join(root, n + "c")) or os.path.exists(base):
				continue
		full = os.path.join(root, n)
		files.append((full, os.path.relpath(full, proj).replace("\\", "/")))
# _ren.py compiled to .rpyc without the trailing c
for root, dirs, names in os.walk(game):
	for n in names:
		if n.endswith("_ren.py"):
			full = os.path.join(root, n[:-7] + ".rpyc")
			if os.path.exists(full):
				files.append((full, os.path.relpath(full, proj).replace("\\", "/")))
seen = set()
with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
	for full, rel in sorted(set(files), key=lambda x: x[1]):
		if rel in seen:
			continue
		seen.add(rel)
		info = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
		info.compress_type = zipfile.ZIP_DEFLATED
		info.external_attr = 0o644 << 16
		with open(full, "rb") as f:
			z.writestr(info, f.read())
print("zip: %s, %d files" % (zpath, len(seen)))
PYZ
}

# ---- the probe game ---------------------------------------------------------
echo "make-test-games: probe"
probe="$out/probe-src"
mkdir -p "$probe/game"
cp "$here/probe/game/script.rpy" "$probe/game/script.rpy"
python3 - "$probe/game" <<'PYPROBE'
import os, sys, struct, zlib, wave, math, pickle, zipfile
game = sys.argv[1]

def png(path, w, h, fn):
	raw = bytearray()
	for y in range(h):
		raw.append(0)
		for x in range(w):
			raw.extend(fn(x, y))
	def chunk(tag, data):
		return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
	data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) \
		+ chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
	open(path, "wb").write(data)

def bg(x, y):
	return ((20 + x) & 0xff, (40 + y) & 0xff, 90)
png(os.path.join(game, "probe_bg.png"), 128, 128, bg)
def dot(x, y):
	dx, dy = x - 31.5, y - 31.5
	return (220, 40, 40) if dx*dx + dy*dy <= 14*14 else (240, 200, 40)
png(os.path.join(game, "probe_dot.png"), 64, 64, dot)

with wave.open(os.path.join(game, "probe.wav"), "wb") as w:
	w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100)
	frames = bytearray()
	for i in range(44100):
		l = int(8000 * math.sin(2*math.pi*440*i/44100))
		r = int(6000 * math.sin(2*math.pi*660*i/44100))
		frames.extend(struct.pack("<hh", l, r))
	w.writeframes(bytes(frames))

# RPA-3.0 with key 0: 40-byte header, data, zlib-compressed index at end
names = ["probe_bg.png", "probe_dot.png", "probe.wav"]
header = 40
data = bytearray()
index = {}
for n in names:
	b = open(os.path.join(game, n), "rb").read()
	index[n] = [(header + len(data), len(b))]
	data.extend(b)
index_pos = header + len(data)
idx = zlib.compress(pickle.dumps(index, protocol=2))
hdr = ("RPA-3.0 %016x %08x\n" % (index_pos, 0)).encode("ascii")
hdr = hdr + b" " * (40 - len(hdr))
open(os.path.join(game, "probe.rpa"), "wb").write(hdr + bytes(data) + idx)
for n in names:
	os.remove(os.path.join(game, n))
os.makedirs(os.path.join(game, "drawings"), exist_ok=True)
open(os.path.join(game, "drawings", "keep.txt"), "w").write("drawings folder\n")
PYPROBE
compile_project "$probe"
zip_game "$probe" "$out/probe.zip"

# ---- the probe changing its resolution at runtime -----------------------------
echo "make-test-games: probe-resize"
resize="$out/probe-resize-src"
rm -rf "$resize"
cp -r "$probe" "$resize"
python3 - "$resize/game/script.rpy" <<'PYRESIZE'
import sys
p = sys.argv[1]
s = open(p).read()
old = """        global probe_ticks
        probe_ticks += 1"""
new = """        global probe_ticks
        probe_ticks += 1
        if probe_ticks == 3:
            renpy.set_physical_size((1600, 900))
            renpy.restart_interaction()"""
assert old in s
s = s.replace(old, new, 1)
old = """        print("probe tick=%d unix=%.6f mono=%.6f rnd=%.6f mouse=%d,%d buttons=%s keys=%s logs=%s saved=[%s] game=[%s] gamelist=[%s] renderer=[%s]" % (
            probe_ticks, time.time(), time.monotonic(), random.random(), mx, my, buttons, held,
            "true" if logs else "false", saved, game_wrote, game_list, renderer))"""
new = """        gx, gy = renpy.get_mouse_pos()
        print("probe tick=%d mouse=%d,%d vmouse=%d,%d physical=%s drawable=%s buttons=%s" % (
            probe_ticks, mx, my, gx, gy, str(renpy.get_physical_size()),
            str(getattr(draw, "drawable_size", None)), buttons))"""
assert old in s
s = s.replace(old, new, 1)
open(p, "w").write(s)
PYRESIZE
rm -f "$resize/game/script.rpyc" "$resize"/game/cache/*.rpyb
compile_project "$resize"
zip_game "$resize" "$out/probe-resize.zip"

# ---- the same probe as Ren'Py 8.0-8.4 wrote scripts (pickle protocol 2) ------
# Ren'Py 8.0 through 8.4 kept Python 2's pickle protocol 2 for .rpyc data, so
# a Python 3 protocol-2 payload does not make a game Ren'Py 7.x. Build the
# probe once with the SDK's protocol forced to 2 to test that distinction.
echo "make-test-games: probe (protocol 2)"
p2sdk="$out/sdk-p2"
rm -rf "$p2sdk"
cp -al "$sdk" "$p2sdk" || cp -a "$sdk" "$p2sdk"
python3 - "$p2sdk/renpy/compat/pickle.py" <<'PYP2'
import os, sys
path = sys.argv[1]
with open(path) as f:
    text = f.read()
old = "PROTOCOL = pickle.HIGHEST_PROTOCOL"
if old not in text:
    raise SystemExit("make-test-games: SDK pickle.py has no PROTOCOL setting")
os.unlink(path)
with open(path, "w") as f:
    f.write(text.replace(old, "PROTOCOL = 2", 1))
PYP2
p2probe="$out/probe-p2-src"
rm -rf "$p2probe"
cp -r "$probe" "$p2probe"
rm -f "$p2probe/game/script.rpyc"
( cd "$p2sdk" && ./renpy.sh "$p2probe" compile ) > "$out/compile-p2.log" 2>&1 || {
	tail -20 "$out/compile-p2.log" >&2
	echo "make-test-games: compiling protocol-2 $p2probe failed" >&2
	exit 1
}
zip_game "$p2probe" "$out/probe-p2.zip"
rm -rf "$p2sdk"

# ---- Ren'Py's tutorial game -------------------------------------------------
echo "make-test-games: tutorial"
tut="$out/tutorial-src"
cp -r "$root/extern/renpy/tutorial" "$tut"
# the source tree has no compiled scripts; compile them with the pinned SDK
compile_project "$tut"
# the tutorial reads its own .rpy sources into the example viewer, so keep them
zip_game "$tut" "$out/tutorial.zip" 1

echo "make-test-games: done -> $out"
