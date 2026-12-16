#!/usr/bin/env bash
# The frontend half of the tests: the package, as Chimera loads it, playing
# this repository's probe game through Chimera's headless runner
# (chimera-run).
#
# - chimera-run: a movie made into a project and the same movie in a
#   hand-written project; the last picture must be the native reference's
#   (build/native/run-native) at that frame.
# - turbo states: a state stored after frames run without drawing must be
#   the same bytes as one stored after the same frames drawn, at frames 150,
#   250 and 299 (Chimera's --check-turbo-states).
#
# Nothing is written under the Chimera checkout; its files are in
# build/frontend.
#
# Usage: tests/run-frontend.sh --chimera-root <chimera checkout>
#        [--package <renpy8.chimeraCore>] [-m <miniBox dir>]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
wb="$root/waterbox"
chimera_root=""
mb="${MINIBOX_DIR:-}"
pkg=""
while [ $# -gt 0 ]; do
	case "$1" in
		--chimera-root) chimera_root="$2"; shift ;;
		--package) pkg="$2"; shift ;;
		-m) mb="$2"; shift ;;
		*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
	shift
done
[ -n "$chimera_root" ] && [ -d "$chimera_root" ] || { echo "say where Chimera is: --chimera-root <chimera checkout>" >&2; exit 2; }
chimera_root="$(cd "$chimera_root" && pwd)"
[ -n "$mb" ] || mb="$chimera_root/extern/chimera-common-minibox"

crun="$chimera_root/build/meson-linux/chimera-run"
rn="$root/build/native/run-native"
game="$root/build/test-games/probe.zip"
work="$root/build/frontend"
rm -rf "$work"
mkdir -p "$work/data" "$work/native" "$work/proj"

ok=0
failed=0
skipped=0
report() {
	printf "%-22s %-6s %s\n" "$1" "$2" "$3"
	case "$2" in PASS) ok=$((ok+1)) ;; SKIP) skipped=$((skipped+1)) ;; *) failed=$((failed+1)) ;; esac
}
printf "%-22s %-6s %s\n" "Check" "Result" "Detail"
printf "%-22s %-6s %s\n" "-----" "------" "------"

[ -x "$rn" ] || { echo "the native reference is not built: $rn (waterbox/link-core.sh native)" >&2; exit 1; }
[ -f "$game" ] || { echo "the probe game is not built: $game (tests/make-test-games.sh)" >&2; exit 1; }

if [ -z "$pkg" ]; then
	if bash "$wb/build-package.sh" -m "$mb" -o "$work/pkg" > "$work/package.log" 2>&1; then
		report "package" PASS "$(grep 'package sha1' "$work/package.log")"
	else
		report "package" FAIL "see build/frontend/package.log"; echo; echo "$ok ok, $failed failed"; exit 1
	fi
	pkg="$work/pkg/renpy8.chimeraCore"
fi
[ -f "$pkg" ] || { echo "no package at $pkg" >&2; exit 1; }

frames=300
cp "$game" "$work/native/game.zip"
printf '{"game":["game.zip"]}' > "$work/native/slots"
printf '{}' > "$work/native/settings"
"$rn" "$work/native" --frames "$frames" --press 3:KeyA,KeyLeftShift:30 --press 5:mx=10000,my=20000:1 \
	--press 40:MouseWheelUp:2 --press 60:KeyRight:20 \
	--screenshot "$((frames - 1)):$work/native.last.tga" > "$work/native.txt" 2> "$work/native.err"
cp "$game" "$work/proj/game.zip"
python3 "$here/make-project.py" "$pkg" "$work/proj/test.chimeraProject" "$frames" \
	"press=Key A:3:30" "press=Key Left Shift:3:30" "axis=Mouse X:5:10000" "axis=Mouse Y:5:20000" \
	"press=Mouse Wheel Up:40:2" "press=Key Right:60:20" log="$work/test.log" \
	-- "game=$work/proj/game.zip"

# ---------------------------------------------------------------- chimera-run
if [ ! -x "$crun" ]; then
	report "engine" SKIP "no chimera-run at $crun"
else
	( cd "$work" && "$crun" --new-project "$work/movie.chimeraProject" "$pkg" "$game" "$work/test.log" > "$work/movie.make.log" 2>&1 \
		&& timeout 900 "$crun" --project "$work/movie.chimeraProject" "$pkg" --files "$(dirname "$game")" --frames "$frames" \
		--screenshot "$((frames - 1))=$work/run.last.tga" --meta "$work/run.meta" > "$work/run.log" 2>&1 )
	if grep -q '^status=OK' "$work/run.meta" 2>/dev/null &&
	   python3 "$here/compare-pictures.py" "$work/native.last.tga" "$work/run.last.tga" > "$work/run.pic" 2>&1; then
		report "engine:movie" PASS "$frames frames from a movie made into a project: the last picture is the reference's, $(cat "$work/run.pic")"
	else
		report "engine:movie" FAIL "$(grep -m1 detail= "$work/run.meta" 2>/dev/null) $(cat "$work/run.pic" 2>/dev/null) (build/frontend/run.log)"
	fi

	( cd "$work" && timeout 900 "$crun" --project "$work/proj/test.chimeraProject" "$pkg" --files "$work/proj" --frames "$frames" \
		--screenshot "$((frames - 1))=$work/proj.last.tga" --meta "$work/proj.meta" > "$work/proj.log" 2>&1 )
	if grep -q '^status=OK' "$work/proj.meta" 2>/dev/null &&
	   python3 "$here/compare-pictures.py" "$work/native.last.tga" "$work/proj.last.tga" > "$work/proj.pic" 2>&1; then
		report "engine:project" PASS "the same movie in a project, the game zip in its slot: the same last picture"
	else
		report "engine:project" FAIL "$(grep -m1 detail= "$work/proj.meta" 2>/dev/null) $(cat "$work/proj.pic" 2>/dev/null) (build/frontend/proj.log)"
	fi

	( cd "$work" && timeout 900 "$crun" --project "$work/proj/test.chimeraProject" "$pkg" --files "$work/proj" \
		--check-turbo-states 150,250,299 > "$work/turbo.log" 2>&1 )
	turbo_rc=$?
	if [ "$turbo_rc" -eq 0 ] && [ "$(grep -c '^turbo-states frame [0-9]*: the same' "$work/turbo.log")" -eq 3 ]; then
		report "engine:turbo-states" PASS "states at frames 150, 250 and 299 of the project are the same bytes drawn or not; $(grep -m1 '^turbo-states: ' "$work/turbo.log" | sed 's/^turbo-states: //')"
	else
		report "engine:turbo-states" FAIL "$(grep '^turbo-states frame' "$work/turbo.log" | cut -c1-200 | paste -sd';' -) (build/frontend/turbo.log)"
	fi
fi

echo
echo "$ok ok, $failed failed, $skipped skipped"
[ "$failed" -eq 0 ]
