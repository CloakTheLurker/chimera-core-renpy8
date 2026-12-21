#!/usr/bin/env bash
# Builds the Ren'Py 8.5 core package, renpy8.chimeraCore.
#
# A package is core.wbx (fixed name) + waterbox.config + default_keybinds.json
# + file_slots.json + languages + the licences, loaded through Chimera's one
# built-in generic adapter. It carries no game: the project brings the game's
# released .zip (game/ under one top-level folder, or at its top).
#
# Usage: ./build-package.sh [-m <miniBox dir>] [-r <chimera root>] [-o <out dir>]
#   -r installs the package into <chimera root>/build/Cores (what CI's publish
#      job does); -o writes it to <out dir> instead. Neither: build/package.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
mb="${MINIBOX_DIR:-}"
chimera_root=""
out=""
while getopts "m:r:o:" opt; do
	case "$opt" in
		m) mb="$OPTARG" ;;
		r) chimera_root="$OPTARG" ;;
		o) out="$OPTARG" ;;
		*) exit 2 ;;
	esac
done

if [ -n "$chimera_root" ]; then
	[ -d "$chimera_root" ] || { echo "no chimera checkout at $chimera_root" >&2; exit 1; }
	chimera_root="$(cd "$chimera_root" && pwd)"
	[ -n "$mb" ] || mb="$chimera_root/extern/chimera-common-minibox"
	[ -n "$out" ] || out="$chimera_root/build/Cores"
fi
[ -n "$mb" ] && [ -d "$mb" ] || { echo "miniBox not found; pass -m <path>, -r <chimera checkout> or set MINIBOX_DIR" >&2; exit 1; }
mb="$(cd "$mb" && pwd)"
[ -n "$out" ] || out="$root/build/package"
[ -n "${RENPY_SDK:-}" ] && [ -d "$RENPY_SDK/renpy/common" ] || {
	echo "build-package: set RENPY_SDK to a Ren'Py 8.5 SDK directory (its renpy/common holds the precompiled common scripts)" >&2
	exit 1
}
mkdir -p "$root/build"

step() { # step <what> <log> <command...>
	local what="$1" log="$2"; shift 2
	if ! "$@" > "$log" 2>&1; then
		grep -n "error:" "$log" | head -10 >&2 || true
		tail -25 "$log" >&2
		echo "build-package: $what failed ($log)" >&2
		exit 1
	fi
}

# host and guest Python, the C libraries, Ren'Py, the runtime archive
step "the native dependencies" "$root/build/package-deps-native.log" sh -c "cd '$root' && JOBS=${JOBS:-$(nproc)} bash waterbox/build-deps.sh native"
step "the native Python" "$root/build/package-python-native.log" sh -c "cd '$root' && JOBS=${JOBS:-$(nproc)} bash waterbox/build-python.sh native"
step "the guest dependencies" "$root/build/package-deps-guest.log" sh -c "cd '$root' && JOBS=${JOBS:-$(nproc)} bash waterbox/build-deps.sh guest -m '$mb'"
step "the guest Python" "$root/build/package-python-guest.log" sh -c "cd '$root' && JOBS=${JOBS:-$(nproc)} bash waterbox/build-python.sh guest"
step "the LLVM builds" "$root/build/package-llvm.log" sh -c "bash '$here/build-llvm.sh' native && bash '$here/build-llvm.sh' guest -m '$mb'"
step "the guest Mesa build" "$root/build/package-mesa.log" bash "$here/setup-mesa.sh" -m "$mb"
step "the guest Ren'Py build" "$root/build/package-renpy.log" sh -c "cd '$root' && JOBS=${JOBS:-$(nproc)} bash waterbox/build-renpy.sh guest -m '$mb'"
step "the runtime archive" "$root/build/package-runtime.log" sh -c "RENPY_SDK='$RENPY_SDK' '$root/build/host-python/bin/python3' '$here/build_runtime.py' '$root/build/host-python' '$root/build/renpy-src' '$root/build/deps' '$root/build/runtime_pak.bin'"
step "the guest link" "$root/build/package-link.log" bash "$here/link-core.sh" guest -m "$mb"
sh "$mb/source/guest/check-wbx.sh" "$root/build/guest/core.wbx"

staging="$root/build/package-staging"
rm -rf "$staging"
mkdir -p "$staging"
cp "$root/build/guest/core.wbx" "$staging/core.wbx"
cp "$here/waterbox.config" "$staging/waterbox.config"
cp "$here/default_keybinds.json" "$staging/default_keybinds.json"
cp "$here/file_slots.json" "$staging/file_slots.json"
cp -r "$here/languages" "$staging/languages"
python3 "$mb/source/guest/package-licenses.py" "$root" "$staging"
python3 "$mb/source/guest/windows/add-windows.py" "$staging"

# ---- version (commit-as-version, stamped by CD) ----
core_version="${CORE_VERSION:-}"
if [ -z "$core_version" ]; then
	if commit="$(git -C "$root" rev-parse --short=12 HEAD 2>/dev/null)"; then
		git -C "$root" diff --quiet --ignore-submodules=dirty HEAD 2>/dev/null || commit="$commit-dirty"
		core_version="$commit+local"
	else
		core_version="unversioned+local"
	fi
fi
core_version_date="$(TZ=UTC git -C "$root" log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd HEAD 2>/dev/null || true)"
python3 - "$staging/waterbox.config" "$core_version" "$core_version_date" <<'PYVER'
import json, sys
path, version, date = sys.argv[1], sys.argv[2], sys.argv[3]
with open(path) as f:
    cfg = json.load(f)
cfg["version"] = version
if date:
    cfg["versionDate"] = date
with open(path, "w") as f:
    json.dump(cfg, f, indent=2)
    f.write("\n")
PYVER

# ---- provenance: what built this exact package (inputs only) ----
gccver="$(gcc -dumpfullversion)"
musl_version="$(cat "$mb/extern/musl/VERSION" 2>/dev/null || echo unknown)"
binutils_version="$(ld --version | head -1 | grep -o '[0-9][0-9.]*$' || echo unknown)"
os_id="$(. /etc/os-release 2>/dev/null && printf '%s %s' "${ID:-unknown}" "${VERSION_ID:-}" || echo unknown)"
guest_kit="$(git -C "$mb" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
renpy_pin="$(git -C "$root/extern/renpy" describe --tags --always 2>/dev/null || echo unknown)"
python3 - "$staging/build.json" <<PYPROV
import json, subprocess
def git(*args, default="unknown"):
    try:
        return subprocess.run(["git", "-C", "$root", *args], capture_output=True,
                              text=True, check=True).stdout.strip()
    except Exception:
        return default
json.dump({
    "version": "$core_version",
    "source": {"commit": git("rev-parse", "HEAD"),
               "origin": git("config", "--get", "remote.origin.url", default=""),
               "dirty": "-dirty" in "$core_version"},
    "toolchain": {"compiler": "gcc $gccver", "binutils": "$binutils_version",
                  "target": "x86_64-linux-musl", "musl": "$musl_version"},
    "guestKit": {"name": "miniBox", "commit": "$guest_kit"},
    "upstream": {"name": "Ren'Py", "pin": "$renpy_pin",
                 "python": "3.12.8", "cython": "3.1.4"},
    "builtOn": "$os_id",
}, open("$staging/build.json", "w"), indent=2, sort_keys=True)
PYPROV

mkdir -p "$out"
zip_path="$out/renpy8.chimeraCore"
rm -f "$zip_path"
python3 - "$staging" "$zip_path" <<'PYEOF'
import hashlib, os, sys, tempfile, zipfile

staging, zip_path = sys.argv[1], sys.argv[2]
FIXED_DATE = (1980, 1, 1, 0, 0, 0)

def write_package(path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for root, dirs, files in os.walk(staging):
            dirs.sort()
            for name in sorted(files):
                full = os.path.join(root, name)
                info = zipfile.ZipInfo(os.path.relpath(full, staging), date_time=FIXED_DATE)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 3
                info.external_attr = 0o644 << 16
                with open(full, "rb") as f:
                    z.writestr(info, f.read())

write_package(zip_path)
with tempfile.NamedTemporaryFile(suffix=".zip") as tmp:
    write_package(tmp.name)
    again = hashlib.sha1(open(tmp.name, "rb").read()).hexdigest()
first = hashlib.sha1(open(zip_path, "rb").read()).hexdigest()
if first != again:
    sys.exit(f"packaging is not deterministic: {first} then {again}")
print(f"package sha1 {first}")
PYEOF

if [ -n "$chimera_root" ]; then
	for cache in "$chimera_root"/build/CoreCache/renpy8-*; do
		[ -d "$cache" ] && rm -rf "$cache" || true
	done
fi
echo "packaged -> $zip_path"
