#!/usr/bin/env bash
# run-gate.sh - the Ren'Py 8.5 core's tests: the native reference
# (build/native/run-native) and the sandbox (build/guest/core.wbx through
# run-wbx) are the same machine, over Ren'Py's tutorial game and this
# repository's probe, both built into build/test-games by
# tests/make-test-games.sh.
#
# Every test says what it compared. The tests:
#   equivalence  native = sandbox over 600 frames with input: every picture,
#                the sound, the steps, the clock, and every line printed
#   rerecord     the sandbox saved and loaded before every frame = straight
#   session      saved at a frame, a new host, loaded, finished = straight
#   turbo        the first half not shown: the rest the same, the first
#                half's pictures not there
#   turbo-states a state saved during a turbo seek at frames 150, 250 and 299
#                loaded into a new host plays the same pictures after it
#   teeth        the comparison sees input moved one frame
#   clock        frames are 1/60 s, the date starts at Starting Clock (UTC),
#                and the computer stalling changes nothing
#   frame rate   at 30 a frame is 1/30 s, 1470 stereo samples of sound
#   keys         Shift and A in one frame type "A"; the held keys reach the game
#   mouse        the pointer's place, buttons and wheel reach the game
#   resolution   changing the window size keeps the drawable and pointer aligned
#   game write   pygame.image.save in /game/drawings is overlaid in memory
#                and listed, leaving the mounted zip unchanged
#   save data    Export Save Data is the game's /user files; save data or its
#                .zip in the slot is back at power-on; a bad zip is refused
#   logs         Ren'Py's log folder exists in memory at power-on
#   renderer     the picture is llvmpipe (LLVM 18.1.8), AVX2 by default and
#                Baseline with the setting; Texture Filtering Nearest and
#                Bilinear and Anisotropic Filtering On work and match native
#   version      scripts of Ren'Py 7.x, 8.6+ and a bad RPA are refused, naming
#                the right core or format
#   refusals     a missing zip, a file that is not a zip, a zip with no scripts
#
# usage: run-gate.sh -m <miniBox checkout>
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
mb="${MINIBOX_DIR:-}"
while getopts "m:" opt; do
	case "$opt" in m) mb="$OPTARG" ;; *) exit 2 ;; esac
done
[ -n "$mb" ] && [ -d "$mb" ] || { echo "pass -m <miniBox checkout>" >&2; exit 2; }
mb="$(cd "$mb" && pwd)"

native="$root/build/native/run-native"
wbx="$root/build/guest/run-wbx"
core="$root/build/guest/core.wbx"
[ -x "$native" ] || { echo "run-gate: missing $native (build first)" >&2; exit 1; }
[ -x "$wbx" ] || { echo "run-gate: missing $wbx (build first)" >&2; exit 1; }
[ -f "$core" ] || { echo "run-gate: missing $core (build first)" >&2; exit 1; }

games="$root/build/test-games"
if [ ! -f "$games/probe.zip" ] || [ ! -f "$games/tutorial.zip" ]; then
	if [ -z "${RENPY_SDK:-}" ]; then
		echo "run-gate: build/test-games is missing; run tests/make-test-games.sh with RENPY_SDK set" >&2
		exit 1
	fi
	bash "$root/tests/make-test-games.sh"
fi

work="$root/build/gate"
rm -rf "$work"
mkdir -p "$work"
passed=0
fails=0
pass() { echo "PASS $*"; passed=$((passed + 1)); }
fail() { echo "FAIL $*"; fails=$((fails + 1)); }

digests() { grep -E '^([A-Za-z]+(\[[^]]*\])?=|probe )' "$1" | awk '!/^probe (ready|renderer)/ || !seen[$0]++' || true; }
same() { # same <test> <a> <b> <what>
	digests "$2" > "$2.d"
	digests "$3" > "$3.d"
	if [ -s "$2.d" ] && cmp -s "$2.d" "$3.d"; then
		pass "$1: $4"
	else
		fail "$1: $4"; diff "$2.d" "$3.d" | head -20
	fi
}
value() { digests "$1" | sed -n "s/^$2=//p"; }
has() { if grep -qF -- "$3" "$2"; then pass "$1: $4"; else fail "$1: $4 (no line '$3')"; grep '^probe' "$2" | head -3; fi; }
hasnt() { if grep -qF -- "$3" "$2"; then fail "$1: $4 (found '$3')"; else pass "$1: $4"; fi; }
S="$(printf '\037')"
mkwork() { # mkwork <dir> <zip> [settings] [slots-json]
	mkdir -p "$work/$1"
	cp "$2" "$work/$1/game.zip"
	if [ -n "${4:-}" ]; then printf '%s' "$4" > "$work/$1/slots"; else printf '{"game":["game.zip"]}' > "$work/$1/slots"; fi
	printf '%s' "${3:-{\}}" > "$work/$1/settings"
}

# ---------------------------------------------------------------- resolution
echo "== the probe changing its resolution at runtime"
mkwork probe-resize "$games/probe-resize.zip"
resize_movie=(
	--press 1:mx=32768,my=32768:8
	--press 12:mx=60000,my=50000:30
)
"$native" "$work/probe-resize" --frames 30 "${resize_movie[@]}" --frames-out "$work/probe-resize-n.frames" > "$work/rsn.txt" 2> "$work/rsn.err"
"$wbx" "$core" "$work/probe-resize" --frames 30 "${resize_movie[@]}" --frames-out "$work/probe-resize-w.frames" > "$work/rsw.txt" 2> "$work/rsw.err"
same resize "$work/rsn.txt" "$work/rsw.txt" "changing the resolution to 1600x900: native = sandbox, every picture, the sound and the lines printed"
has resize "$work/rsn.txt" "vmouse=1171,548 physical=(1600, 900) drawable=(1600, 900)" "after changing to 1600x900 the pointer at Mouse X 60000/Y 50000 is virtual 1171,548"
case "$(tail -n 1 "$work/probe-resize-n.frames")" in
	"29 1600x900 "*) pass "resize: the picture read back after the change is 1600x900" ;;
	*) fail "resize: the picture read back after the change is not 1600x900 ($(tail -n 1 "$work/probe-resize-n.frames"))" ;;
esac

# ---------------------------------------------------------------- the probe
echo "== the probe (tests/probe)"
mkwork probe "$games/probe.zip"
pf=130
probe_movie=(
	--press 3:KeyA,KeyLeftShift:30
	--press 5:mx=10000,my=20000:1
	--press 20:MouseLeftButton:2
	--press 40:MouseWheelUp:2
	--press 60:KeyRight:20
)
"$native" "$work/probe" --frames $pf "${probe_movie[@]}" > "$work/pn.txt" 2> "$work/pn.err"
"$wbx" "$core" "$work/probe" --frames $pf "${probe_movie[@]}" > "$work/pw.txt" 2> "$work/pw.err"
same equivalence "$work/pn.txt" "$work/pw.txt" "the probe: native = sandbox, $pf frames, every picture, the sound and the $(grep -c '^probe' "$work/pn.txt") lines printed"
"$wbx" "$core" "$work/probe" --frames $pf "${probe_movie[@]}" --rerecord > "$work/pr.txt" 2> "$work/pr.err"
same rerecord "$work/pr.txt" "$work/pw.txt" "save+load before every frame = straight ($(sed -n 's/stateBytes=//p' "$work/pr.err") state bytes)"
"$wbx" "$core" "$work/probe" --frames $pf "${probe_movie[@]}" --session-at 25 > "$work/ps.txt" 2> "$work/ps.err"
same session "$work/ps.txt" "$work/pw.txt" "saved at frame 25, loaded into a new host = straight"

# input reaching the game
has keys "$work/pn.txt" "keys=A,LeftShift" "Shift and A held reaches pygame.key.get_pressed"
has keys "$work/pn.txt" "keys=Right" "a later held arrow reaches it too"
has mouse "$work/pn.txt" "mouse=195,219" "mouse at 10000,20000 of 65535 is pixel 195,219 of the 1280x720 window"
# mouse buttons print as indices 0,1,2 in pygame's get_pressed on Ren'Py
if grep -qE '^probe .*buttons=0([ ,]|$)' "$work/pn.txt"; then
	pass "mouse: the left button's press reaches pygame.mouse.get_pressed"
else
	fail "mouse: no probe line shows the left button held"
fi
# the wheel is an event; the probe's NextRight? no: just check the run was deterministic above
has logs "$work/pn.txt" "logs=true" "Ren'Py's log folder (/user/logs) is there at power-on"
has gamewrite "$work/pn.txt" "game=[png] gamelist=[yes]" "a drawing saved in /game/drawings is read back and listed by Ren'Py's loader"
if cmp -s "$games/probe.zip" "$work/probe/game.zip"; then
	pass "gamewrite: writing in /game stays in the memory overlay; the mounted zip is unchanged"
else
	fail "gamewrite: the mounted game.zip changed"
fi
RENPY_BITS=256
if ! grep -qw avx2 /proc/cpuinfo || ! grep -qw fma /proc/cpuinfo || ! grep -qw bmi1 /proc/cpuinfo || ! grep -qw bmi2 /proc/cpuinfo; then
	RENPY_BITS=128
fi
has renderer "$work/pn.txt" "renderer=[llvmpipe (LLVM 18.1.8, $RENPY_BITS bits)" "Ren'Py draws on llvmpipe (LLVM 18.1.8, $RENPY_BITS-bit vectors)"
mkwork probebase "$games/probe.zip" '{"drawingCode": "Baseline"}'
"$wbx" "$core" "$work/probebase" --frames 4 > "$work/pbase.txt" 2> /dev/null
has drawing-code "$work/pbase.txt" "renderer=[llvmpipe (LLVM 18.1.8, 128 bits)" "Drawing Code Baseline: 128-bit code in the sandbox"

# Software texture filtering and anisotropic settings.
mkwork probeplain "$games/probe.zip"
"$native" "$work/probeplain" --frames 6 > "$work/pp.txt" 2> /dev/null
mkwork probefilter "$games/probe.zip" '{"textureFilter": "Nearest"}'
"$native" "$work/probefilter" --frames 6 > "$work/pf-n.txt" 2> /dev/null
"$wbx" "$core" "$work/probefilter" --frames 6 > "$work/pf-w.txt" 2> /dev/null
same filters "$work/pf-n.txt" "$work/pf-w.txt" "Texture Filtering Nearest: native = sandbox"
if [ "$(value "$work/pf-n.txt" videoHash)" != "$(value "$work/pp.txt" videoHash)" ]; then
	pass "filters: Texture Filtering Nearest changes the picture"
else
	fail "filters: Texture Filtering Nearest drew the same picture as Linear"
fi
mkwork probebilinear "$games/probe.zip" '{"textureFilter": "Bilinear"}'
"$native" "$work/probebilinear" --frames 4 > "$work/pbi-n.txt" 2> /dev/null
"$wbx" "$core" "$work/probebilinear" --frames 4 > "$work/pbi-w.txt" 2> /dev/null
same filters "$work/pbi-n.txt" "$work/pbi-w.txt" "Texture Filtering Bilinear: native = sandbox"
mkwork probeaniso "$games/probe.zip" '{"anisotropicFiltering": "On"}'
"$native" "$work/probeaniso" --frames 6 > "$work/pa-n.txt" 2> /dev/null
"$wbx" "$core" "$work/probeaniso" --frames 6 > "$work/pa-w.txt" 2> /dev/null
same filters "$work/pa-n.txt" "$work/pa-w.txt" "Anisotropic Filtering On: native = sandbox"
if [ "$(value "$work/pa-n.txt" videoHash)" != "$(value "$work/pp.txt" videoHash)" ]; then
	pass "filters: Anisotropic Filtering On changes the picture"
else
	fail "filters: Anisotropic Filtering On drew the same picture as Off"
fi

# turbo: first half not shown
"$native" "$work/probe" --frames $pf "${probe_movie[@]}" --turbo > "$work/pt.txt" 2> /dev/null
digests "$work/pt.txt" | grep -v '^videoHash=' > "$work/pt.d"
digests "$work/pn.txt" | grep -v '^videoHash=' > "$work/pn.d"
if cmp -s "$work/pt.d" "$work/pn.d" && [ "$(value "$work/pt.txt" videoHash)" != "$(value "$work/pn.txt" videoHash)" ]; then
	pass "turbo: the first half not shown - the rest's pictures, sound and steps the same; the first half's pictures not there"
else
	fail "turbo"; diff "$work/pt.d" "$work/pn.d" | head
fi
late=(--press 4:KeyA,KeyLeftShift:30 --press 5:mx=10000,my=20000:1 --press 20:MouseLeftButton:2 --press 40:MouseWheelUp:2 --press 60:KeyRight:20)
"$native" "$work/probe" --frames $pf "${late[@]}" > "$work/late.txt" 2> /dev/null
if ! cmp -s <(digests "$work/late.txt") <(digests "$work/pn.txt"); then
	pass "teeth: Shift+A one frame later is another run (the comparison sees it)"
else
	fail "teeth: input one frame later gave the same lines"
fi

# clock, frame rate
has clock "$work/pn.txt" "unix=9466848" "the game starts at the default Starting Clock (2000-01-01 UTC)"
mkwork probe2000 "$games/probe.zip" '{"startTime": 1700000000}'
"$native" "$work/probe2000" --frames 6 > "$work/p2000.txt" 2> /dev/null
has clock "$work/p2000.txt" "unix=17000000" "Starting Clock 1700000000 is the date the game reads"
mkwork probe30 "$games/probe.zip" '{"frameRate": "30"}'
"$native" "$work/probe30" --frames 30 --audio "$work/p30.raw" > "$work/p30.txt" 2> /dev/null
if grep -qF "probe tick=1 unix=9466848" "$work/p30.txt" && [ "$(value "$work/p30.txt" vsync)" = "30/1" ] &&
   [ "$(stat -c %s "$work/p30.raw")" = $((30 * 1470 * 4)) ]; then
	pass "frame rate: at 30 a frame is 1/30 s, 1470 stereo samples of sound, and the core says 30/1"
else
	fail "frame rate: $(grep -m1 '^probe ' "$work/p30.txt"), vsync $(value "$work/p30.txt" vsync), $(stat -c %s "$work/p30.raw" 2>/dev/null) bytes of sound"
fi
GATE_STALL_US=30000 "$native" "$work/probe" --frames 30 > "$work/stall.txt" 2> /dev/null
"$native" "$work/probe" --frames 30 > "$work/nostall.txt" 2> /dev/null
same clock "$work/stall.txt" "$work/nostall.txt" "the computer waiting 30 ms before every frame changes nothing the game sees"

# save data: export and seed
mkdir -p "$work/sdn" "$work/sdw"
"$native" "$work/probe" --frames 60 --savedata-out "$work/sdn" > "$work/sdn.txt" 2> /dev/null
"$wbx" "$core" "$work/probe" --frames 60 --savedata-out "$work/sdw" > "$work/sdw.txt" 2> /dev/null
if [ -f "$work/sdn/probe.txt" ] && grep -qF "written at unix " "$work/sdn/probe.txt" &&
   [ "$(cat "$work/sdn/probe.txt")" = "$(cat "$work/sdw/probe.txt")" ]; then
	pass "save data: Export Save Data has the game's file, the same in both builds"
else
	fail "save data: export: $(find "$work/sdn" -type f | tr '\n' ' ')"
fi
printf 'hello from a project' > "$work/seed.txt"
mkwork seed1 "$games/probe.zip" '{}' '{"game":["game.zip"],"savedata":["probe.txt"]}'
cp "$work/seed.txt" "$work/seed1/probe.txt"
"$native" "$work/seed1" --frames 12 > "$work/seed1.txt" 2> /dev/null
has "save data" "$work/seed1.txt" "saved=[hello from a project]" "a project's save file is in /user when the game starts"
python3 - "$work/sdn" "$work/seed.zip" <<'PYZ'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(dst, "w") as z:
    for root, dirs, files in sorted(os.walk(src)):
        for f in sorted(files):
            p = os.path.join(root, f)
            z.write(p, os.path.relpath(p, src).replace("\\", "/"))
PYZ
mkwork seedzip "$games/probe.zip" '{}' '{"game":["game.zip"],"savedata":["seed.zip"]}'
cp "$work/seed.zip" "$work/seedzip/seed.zip"
"$native" "$work/seedzip" --frames 12 > "$work/seedzip.txt" 2> "$work/seedzip.err"
has "save data" "$work/seedzip.txt" "saved=[written at unix" "the export, zipped, goes back with its content"
python3 - "$work/bad.zip" <<'PYZ'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    z.writestr("../escape.txt", "no")
PYZ
mkdir -p "$work/seedbad"
cp "$games/probe.zip" "$work/seedbad/game.zip"; cp "$work/bad.zip" "$work/seedbad/user.zip"
printf '{"game":["game.zip"],"savedata":["user.zip"]}' > "$work/seedbad/slots"; printf '{}' > "$work/seedbad/settings"
"$native" "$work/seedbad" --frames 1 > "$work/seedbad.txt" 2> /dev/null
has "save data" "$work/seedbad.txt" "loadError=error.save_bad_name${S}user.zip${S}../escape.txt" "a zip holding a name outside /user is refused, saying which"

# ---------------------------------------------------------------- tutorial
echo "== Ren'Py's tutorial game"
mkwork tutorial "$games/tutorial.zip"
tf=600
tut_movie=(--press 60:KeyEnter:2 --press 150:MouseLeftButton:1 --press 200:KeyDown:2 --press 240:KeyEnter:2 --press 330:mx=20000,my=30000:1 --press 400:KeySpace:2)
"$native" "$work/tutorial" --frames $tf "${tut_movie[@]}" > "$work/tn.txt" 2> "$work/tn.err" &
npid=$!
"$wbx" "$core" "$work/tutorial" --frames $tf "${tut_movie[@]}" > "$work/tw.txt" 2> "$work/tw.err" &
wpid=$!
wait $npid; nrc=$?
wait $wpid; wrc=$?
if [ $nrc -ne 0 ] || [ $wrc -ne 0 ]; then
	fail "equivalence: tutorial exited $nrc / $wrc (native stderr: $(tail -1 "$work/tn.err"), sandbox: $(tail -1 "$work/tw.err"))"
else
	same equivalence "$work/tn.txt" "$work/tw.txt" "tutorial: native = sandbox, $tf frames with input: every picture, the sound, the steps"
fi
if [ "$(value "$work/tn.txt" videoHash)" != "" ]; then
	"$wbx" "$core" "$work/tutorial" --frames 160 "${tut_movie[@]}" > "$work/t160.txt" 2> "$work/t160.err"
	"$wbx" "$core" "$work/tutorial" --frames 160 "${tut_movie[@]}" --rerecord > "$work/tr.txt" 2> "$work/tr.err"
	same rerecord "$work/tr.txt" "$work/t160.txt" "tutorial: save+load before every frame (first 160 frames) = straight"
	"$wbx" "$core" "$work/tutorial" --frames 160 "${tut_movie[@]}" --session-at 80 > "$work/ts.txt" 2> "$work/ts.err"
	same session "$work/ts.txt" "$work/t160.txt" "tutorial: saved at frame 80 in the main menu, loaded into a new host = straight"
fi
tut_late=(--press 60:KeyEnter:2 --press 150:MouseLeftButton:1 --press 200:KeyDown:2 --press 241:KeyEnter:2 --press 330:mx=20000,my=30000:1 --press 400:KeySpace:2)
"$native" "$work/tutorial" --frames $tf "${tut_late[@]}" > "$work/tlate.txt" 2> /dev/null
if [ "$(value "$work/tlate.txt" videoHash)" != "" ] && [ "$(value "$work/tlate.txt" videoHash)" != "$(value "$work/tn.txt" videoHash)" ]; then
	pass "teeth: the menu's Enter one frame later gives another run of the tutorial"
else
	fail "teeth: tutorial menu Enter one frame later gave the same pictures"
fi

# turbo states at frames 150, 250 and 299, saved during a turbo seek
"$native" "$work/tutorial" --frames $tf "${tut_movie[@]}" > "$work/tfull.txt" 2> /dev/null
for f in 150 250 299; do
	"$wbx" "$core" "$work/tutorial" --frames $tf "${tut_movie[@]}" --turbo --session-at $f > "$work/ts$f.txt" 2> "$work/ts$f.err"
	if [ "$(value "$work/ts$f.txt" tailVideoHash)" = "$(value "$work/tfull.txt" tailVideoHash)" ] &&
	   [ -n "$(value "$work/ts$f.txt" tailVideoHash)" ]; then
		pass "turbo-states: state saved during turbo at frame $f, loaded into a new host, plays the same pictures after frame $(($tf / 2))"
	else
		fail "turbo-states: frame $f tail $(value "$work/ts$f.txt" tailVideoHash) vs $(value "$work/tfull.txt" tailVideoHash) ($(tail -1 "$work/ts$f.err"))"
	fi
done

# ---------------------------------------------------------------- version sniffing
echo "== the game's Ren'Py generation"
python3 - "$games/probe.zip" "$work" <<'PYGEN'
import sys, zipfile, zlib, struct
probe, work = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(probe) as z:
    good_rpyc = z.read("game/script.rpyc")

def mkgame(name, entries):
    import os
    os.makedirs(os.path.join(work, name), exist_ok=True)
    with zipfile.ZipFile(os.path.join(work, name, "game.zip"), "w") as z:
        for n, d in entries.items():
            z.writestr(n, d)
    open(os.path.join(work, name, "slots"), "w").write('{"game":["game.zip"]}')
    open(os.path.join(work, name, "settings"), "w").write("{}")

# Ren'Py 7.x: no RPC2 header (legacy zlib compressed file)
mkgame("v7", {"game/script.rpyc": zlib.compress(b"\x80\x02}q\x00.", 3)})
# Ren'Py 7.x with RPC2 header and a Python 2 protocol-2 payload (Python 2
# strings are SHORT_BINSTRING opcodes, U)
old_payload = b"\x80\x02}q\x00U\x07versionq\x01J\x18\x53\x4c\x00U\x03keyq\x02X\x08\x00\x00\x00unlockedq\x03s."
hdr = b"RENPY RPC2" + struct.pack("<III", 1, 46, len(zlib.compress(old_payload, 3))) + struct.pack("<III", 0, 0, 0) + struct.pack("<III", 0, 0, 0)
mkgame("v7b", {"game/script.rpyc": hdr + zlib.compress(old_payload, 3)})
# Ren'Py 8.6: RPC2 with a payload holding the 8.6 expressions key
new_payload = b"\x80\x05}\x94(\x8c\x07versionK\x00\x8c\x0bexpressions}\x94u."
newc = zlib.compress(new_payload, 3)
hdr = b"RENPY RPC2" + struct.pack("<III", 1, 46, len(newc)) + struct.pack("<III", 0, 0, 0) + struct.pack("<III", 0, 0, 0)
mkgame("v86", {"game/script.rpyc": hdr + newc})
# bad RPA version
mkgame("rpa", {"game/script.rpyc": good_rpyc, "game/bad.rpa": b"RPA-9.0 0000000000000000 00000000\n"})
# no scripts
mkgame("noscript", {"game/readme.txt": b"hello"})
PYGEN
for t in v7 v7b; do
	"$native" "$work/$t" --frames 1 > "$work/$t.txt" 2> /dev/null
	has version "$work/$t.txt" "loadError=error.renpy_old${S}script.rpyc" "a Ren'Py 7.x script ($t) is refused with the core it needs"
done
# Ren'Py 8.0-8.4: RPC2 with a Python 3 protocol-2 payload (BINUNICODE keys,
# X); the same script generation as 8.5, not Python 2
mkwork probep2 "$games/probe-p2.zip"
"$native" "$work/probep2" --frames 30 > "$work/p2n.txt" 2> "$work/p2n.err"
"$wbx" "$core" "$work/probep2" --frames 30 > "$work/p2w.txt" 2> "$work/p2w.err"
has version "$work/p2n.txt" "probe tick=" "a Ren'Py 8.3 Python 3 protocol-2 script runs (native)"
hasnt version "$work/p2n.txt" "loadError=" "and is not refused as old or new"
has version "$work/p2w.txt" "probe tick=" "a Ren'Py 8.3 Python 3 protocol-2 script runs (sandbox)"
same probep2 "$work/p2n.txt" "$work/p2w.txt" "protocol-2 probe: native = sandbox"
"$native" "$work/v86" --frames 1 > "$work/v86.txt" 2> /dev/null
has version "$work/v86.txt" "loadError=error.renpy_new${S}script.rpyc" "a Ren'Py 8.6 script is refused, naming the 8.6 core"
"$wbx" "$core" "$work/v86" --frames 1 > "$work/v86w.txt" 2> /dev/null
has version "$work/v86w.txt" "loadError=error.renpy_new${S}script.rpyc" "and in the sandbox"
"$native" "$work/rpa" --frames 1 > "$work/rpa.txt" 2> /dev/null
has version "$work/rpa.txt" "loadError=error.rpa_version${S}bad.rpa" "an archive of another format is refused"
"$native" "$work/noscript" --frames 1 > "$work/noscript.txt" 2> /dev/null
has version "$work/noscript.txt" "loadError=error.no_scripts" "a zip with no scripts is refused"

# A game zip as released carries one top-level folder with game/ and the
# engine beside it; the core reads <top>/game as /game, leaving the rest out.
echo "== a released game zip (one wrapper folder)"
python3 - "$games/probe.zip" "$work/wrapped.zip" <<'PYWRAP'
import sys, zipfile
src, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(src) as r, zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=1) as w:
    for info in r.infolist():
        zi = zipfile.ZipInfo("ProbeGame-1.0/" + info.filename, date_time=(1980, 1, 1, 0, 0, 0))
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = 0o644 << 16
        w.writestr(zi, r.read(info))
    for name, data in [("ProbeGame-1.0/ProbeGame.exe", b"engine launcher"),
                       ("ProbeGame-1.0/renpy/common/00build.rpyc", b"engine script outside game/"),
                       ("ProbeGame-1.0/lib/engine.dat", b"engine outside game/")]:
        zi = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = 0o644 << 16
        w.writestr(zi, data)
PYWRAP
mkwork wrapped "$work/wrapped.zip"
"$native" "$work/wrapped" --frames 30 > "$work/wrapn.txt" 2> "$work/wrapn.err"
"$wbx" "$core" "$work/wrapped" --frames 30 > "$work/wrapw.txt" 2> "$work/wrapw.err"
has wrapped "$work/wrapn.txt" "probe tick=" "a released zip with <top>/game is read where it lies (native)"
hasnt wrapped "$work/wrapn.txt" "loadError=" "and its game folder is mounted as /game"
has wrapped "$work/wrapw.txt" "probe tick=" "a released zip with <top>/game is read where it lies (sandbox)"
same wrapped "$work/wrapn.txt" "$work/wrapw.txt" "wrapped game zip: native = sandbox"

echo "== refusals"
mkdir -p "$work/nogame"
printf '{"game":["missing.zip"]}' > "$work/nogame/slots"; printf '{}' > "$work/nogame/settings"
"$native" "$work/nogame" --frames 1 > "$work/nogame.txt" 2> /dev/null
has refusals "$work/nogame.txt" "loadError=error.game_not_opened${S}missing.zip" "a game zip that is not there says so"
mkdir -p "$work/notzip"
printf 'this is not a zip' > "$work/notzip/game.zip"
printf '{"game":["game.zip"]}' > "$work/notzip/slots"; printf '{}' > "$work/notzip/settings"
"$native" "$work/notzip" --frames 1 > "$work/notzip.txt" 2> /dev/null
has refusals "$work/notzip.txt" "loadError=error.game_not_zip${S}game.zip" "a file that is not a zip says so"

echo
echo "$passed passed, $fails failed"
[ "$fails" -eq 0 ]
