#!/usr/bin/env bash
# Provides LLVM 18.1.8 for Mesa's llvmpipe (setup-mesa.sh), which turns
# shaders into machine code instead of interpreting them pixel by pixel as
# softpipe does:
#   build-llvm.sh native             for this computer (the native reference)
#   build-llvm.sh guest -m <miniBox> for the sandbox
#
# The LLVM sources take hours to compile on the reference laptop (two cores),
# so both flavours are the pinned 18.1.8 prebuilt static libraries instead:
#   native: conda-forge llvmdev 18.1.8 (glibc, gcc, all LLVM targets, EH off)
#   guest:  Alpine 3.20 llvm18-static + llvm18-dev 18.1.8-r1 (musl, gcc,
#           all LLVM targets, EH on)
# Both are RTTI on, threads on, assertions off, no CET, and Mesa's llvmpipe
# selects the target CPU itself (mesa-patches/0001, 0002). Only the X86
# libraries are linked by link-core.sh. zstd 1.5.6 is built from source for
# each flavour without LTO (LLVMSupport's Compression.cpp references it if it
# is ever pulled in). Alpine's guest libraries use the red zone, so their
# affected objects are recompiled from the pinned LLVM source with miniBox's
# flags (fix-llvm-redzone.py).
# Set CHIMERA_LLVM_TARBALLS to a directory holding the six archives needed
# for an offline build.
set -euo pipefail
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$HOME/.local/bin"

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
flavour="${1:-}"
shift || true
minibox="${MINIBOX_DIR:-}"
jobs="$(nproc)"
while getopts "m:j:" opt; do
	case "$opt" in
		m) minibox="$OPTARG" ;;
		j) jobs="$OPTARG" ;;
		*) exit 2 ;;
	esac
done

version="18.1.8"
cache="${CHIMERA_DEPS_DIR:-$root/build/deps}"
out="$root/build/llvm-$flavour"
zdeps="$root/build/llvm-deps"

case "$flavour" in native | guest) ;; *) echo "usage: $0 native|guest [-m <miniBox>] [-j N]" >&2; exit 2 ;; esac
if [ "$flavour" = guest ] && [ -z "$minibox" ]; then
	echo "llvm: the guest flavour needs -m <miniBox checkout>" >&2
	exit 1
fi

if [ -f "$out/.chimera-built" ]; then
	echo "llvm: already ready in $out"
	exit 0
fi
mkdir -p "$cache"

fetch() { # fetch <url> <file> <sha256>
	local url="$1" file="$2" sha="$3"
	if [ ! -f "$file" ]; then
		if [ -n "${CHIMERA_LLVM_TARBALLS:-}" ] && [ -f "$CHIMERA_LLVM_TARBALLS/$(basename "$file")" ]; then
			cp "$CHIMERA_LLVM_TARBALLS/$(basename "$file")" "$file.part"
		else
			echo "llvm: fetching $url"
			curl -fL --retry 3 -o "$file.part" "$url"
		fi
		mv "$file.part" "$file"
	fi
	echo "$sha  $file" | sha256sum -c - > /dev/null || {
		echo "llvm: $file is not the pinned archive ($sha)" >&2
		exit 1
	}
}

zstd_python() {
	local py=""
	for cand in python3 "$root/build/mesa-build-venv/bin/python3" \
		"$root/build/llvm-build-venv/bin/python3"; do
		if command -v "$cand" >/dev/null 2>&1 && "$cand" -c 'import zstandard' 2>/dev/null; then
			py="$(command -v "$cand")"
			break
		fi
	done
	if [ -z "$py" ]; then
		venv="$root/build/llvm-build-venv"
		python3 -m venv "$venv"
		"$venv/bin/pip" -q install zstandard
		py="$venv/bin/python3"
	fi
	echo "$py"
}

# zstd static library from the pinned source, built for this flavour without
# LTO (LLVM's Compression.cpp names ZSTD_* if it is ever linked in).
zstd_tar="$cache/zstd-1.5.6.tar.gz"
fetch "https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz" \
	"$zstd_tar" "8c29e06cf42aacc1eafc4077ae2ec6c6fcb96a626157e0593d5e82a34fd403c1"
zsrc="$root/build/zstd-src"
if [ ! -f "$zsrc/.chimera-unpacked" ]; then
	rm -rf "$zsrc"
	mkdir -p "$zsrc"
	tar -xzf "$zstd_tar" -C "$zsrc" --strip-components=1
	touch "$zsrc/.chimera-unpacked"
fi
zdeps="$root/build/llvm-deps/$flavour"
if [ ! -f "$zdeps/libzstd.a" ]; then
	zbuild="$root/build/llvm-deps/$flavour-build"
	rm -rf "$zbuild"
	mkdir -p "$zbuild" "$zdeps"
	zopts=(
		-G Ninja -S "$zsrc/build/cmake" -B "$zbuild"
		-DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_STATIC=ON
		-DZSTD_BUILD_TESTS=OFF -DZSTD_BUILD_CONTRIB=OFF -DZSTD_MULTITHREAD_SUPPORT=OFF
		-DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"
	)
	if [ "$flavour" = native ]; then
		cmake "${zopts[@]}" -DCMAKE_C_COMPILER=/usr/bin/gcc \
			-DCMAKE_C_FLAGS="-g0 -fcf-protection=none" > /dev/null
	else
		sr="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
		[ -f "$sr/lib/musl-gcc.specs" ] || sr="$minibox/build/meson-cpp/guest-sysroot"
		[ -f "$sr/lib/musl-gcc.specs" ] || { echo "llvm: guest sysroot not found" >&2; exit 1; }
		uapi="$root/build/guest-uapi"
		if [ ! -e "$uapi/linux" ]; then
			mkdir -p "$uapi"
			ln -sfn /usr/include/linux "$uapi/linux"
			ln -sfn /usr/include/asm-generic "$uapi/asm-generic"
			if [ -d /usr/include/x86_64-linux-gnu/asm ]; then
				ln -sfn /usr/include/x86_64-linux-gnu/asm "$uapi/asm"
			else
				ln -sfn /usr/include/asm "$uapi/asm"
			fi
		fi
		cat > "$zbuild/cc" <<EOF
#!/bin/sh
exec /usr/bin/gcc "\$@" -specs "$sr/lib/musl-gcc.specs" -mcmodel=large -fcf-protection=none -fno-stack-protector -fno-pic -fno-pie -mstack-protector-guard=global -idirafter "$uapi" -DCHIMERA_GUEST
EOF
		chmod +x "$zbuild/cc"
		cmake "${zopts[@]}" -DCMAKE_C_COMPILER="$zbuild/cc" -DCMAKE_C_FLAGS="-g0" > /dev/null
	fi
	ninja -C "$zbuild" -j "$jobs" > /dev/null
	cp "$zbuild/lib/libzstd.a" "$zdeps/libzstd.a"
	rm -rf "$zbuild"
fi

tmp="$out.tmp"
rm -rf "$tmp"
mkdir -p "$tmp"

case "$flavour" in
	native)
		conda="$cache/conda-llvmdev-18.1.8.conda"
		fetch "https://conda.anaconda.org/conda-forge/linux-64/llvmdev-18.1.8-default_hddf928d_6.conda" \
			"$conda" "45e998bd2802bba45a8649cb40185457343ea88f0002078c633986ec2322fe73"
		py="$(zstd_python)"
		"$py" - "$conda" "$tmp" <<'PY'
import sys, zipfile, tarfile, zstandard
conda, dest = sys.argv[1], sys.argv[2]
z = zipfile.ZipFile(conda)
name = [n for n in z.namelist() if n.startswith("pkg-") and n.endswith(".tar.zst")][0]
d = zstandard.ZstdDecompressor()
with z.open(name) as f:
    with d.stream_reader(f) as r:
        with tarfile.open(fileobj=r, mode="r|") as t:
            t.extractall(dest, filter="tar")
PY
		chmod +x "$tmp/bin/llvm-config"
		;;
	guest)
		apk_static="$cache/alpine-llvm18-static-18.1.8-r1.apk"
		apk_dev="$cache/alpine-llvm18-dev-18.1.8-r1.apk"
		fetch "https://dl-cdn.alpinelinux.org/alpine/v3.20/main/x86_64/llvm18-static-18.1.8-r1.apk" \
			"$apk_static" "f99481bd8416ae72c5d6b85e66505a8f0b4419e3f777178c9bff788bb171900f"
		fetch "https://dl-cdn.alpinelinux.org/alpine/v3.20/main/x86_64/llvm18-dev-18.1.8-r1.apk" \
			"$apk_dev" "477cdea6c9c8365480227da3642c8969ff17515781d45ae6838d6df0cbec3a1f"
		mkdir -p "$tmp/extract"
		tar -xzf "$apk_static" -C "$tmp/extract" 2>/dev/null
		tar -xzf "$apk_dev" -C "$tmp/extract" 2>/dev/null
		[ -d "$tmp/extract/usr/lib/llvm18/lib" ] || {
			echo "llvm: the Alpine archives did not contain usr/lib/llvm18" >&2
			exit 1
		}
		mv "$tmp/extract/usr/lib/llvm18" "$tmp/llvm"
		rm -rf "$tmp/extract"
		;;
esac

rm -rf "$out"
if [ "$flavour" = guest ]; then
	mv "$tmp/llvm" "$out"
	rm -rf "$tmp"
else
	mv "$tmp" "$out"
fi
if [ "$flavour" = guest ]; then
	[ -x "$out/bin/llvm-config" ] || chmod +x "$out/bin/llvm-config"
	[ -x "$out/bin/llvm-config" ] || {
		echo "llvm: guest llvm-config is missing" >&2
		exit 1
	}
	# Alpine's static libraries use the red zone; recompile the objects that
	# do from the pinned source with the guest kit's flags.
	if [ ! -f "$out/.redzone-patched" ]; then
		llvm_src_tar="$cache/llvm-project-18.1.8.src.tar.xz"
		fetch "https://github.com/llvm/llvm-project/releases/download/llvmorg-18.1.8/llvm-project-18.1.8.src.tar.xz" \
			"$llvm_src_tar" "0b58557a6d32ceee97c8d533a59b9212d87e0fc4d2833924eb6c611247db2f2a"
		llvm_src="$root/build/llvm-src"
		if [ ! -f "$llvm_src/llvm/CMakeLists.txt" ]; then
			rm -rf "$llvm_src"
			mkdir -p "$llvm_src"
			tar -xJf "$llvm_src_tar" -C "$llvm_src" --strip-components=1
		fi
		tools_conda="$cache/conda-llvm-tools-18.1.8.conda"
		fetch "https://conda.anaconda.org/conda-forge/linux-64/llvm-tools-18.1.8-hc9dba70_0.conda" \
			"$tools_conda" "e39e56a8ca3cee4f5ed370f12987b2d79ca1d66bbd3162ee5042ee8d3f0294ba"
		tools_dir="$root/build/conda-llvm-tools"
		if [ ! -x "$tools_dir/bin/llvm-tblgen" ]; then
			rm -rf "$tools_dir"
			mkdir -p "$tools_dir"
			py="$(zstd_python)"
			"$py" - "$tools_conda" "$tools_dir" <<'PY'
import sys, zipfile, tarfile, zstandard
conda, dest = sys.argv[1], sys.argv[2]
z = zipfile.ZipFile(conda)
name = [n for n in z.namelist() if n.startswith("pkg-") and n.endswith(".tar.zst")][0]
d = zstandard.ZstdDecompressor()
with z.open(name) as f:
    with d.stream_reader(f) as r:
        with tarfile.open(fileobj=r, mode="r|") as t:
            t.extractall(dest, filter="tar")
PY
			chmod +x "$tools_dir/bin/llvm-tblgen"
		fi
		sr="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
		[ -f "$sr/lib/musl-gcc.specs" ] || sr="$minibox/build/meson-cpp/guest-sysroot"
		[ -f "$sr/lib/musl-gcc.specs" ] || { echo "llvm: guest sysroot not found" >&2; exit 1; }
		uapi="$root/build/guest-uapi"
		if [ ! -e "$uapi/linux" ]; then
			mkdir -p "$uapi"
			ln -sfn /usr/include/linux "$uapi/linux"
			ln -sfn /usr/include/asm-generic "$uapi/asm-generic"
			if [ -d /usr/include/x86_64-linux-gnu/asm ]; then
				ln -sfn /usr/include/x86_64-linux-gnu/asm "$uapi/asm"
			else
				ln -sfn /usr/include/asm "$uapi/asm"
			fi
		fi
		gxx="$out/guest-cxx"
		gccw="$out/guest-cc"
		gccver="$(basename "$(ls -d "$sr"/include/c++/* | head -1)")"
		cat > "$gxx" <<EOF
#!/bin/sh
exec /usr/bin/g++ "\$@" -specs "$sr/lib/musl-gcc.specs" -mcmodel=large -fcf-protection=none -fno-stack-protector -fno-pic -fno-pie -mstack-protector-guard=global -idirafter "$uapi" -DCHIMERA_GUEST -fexceptions -include cstdint -isystem "$sr/include/c++/$gccver" -isystem "$sr/include/c++/$gccver/x86_64-linux-musl"
EOF
		cat > "$gccw" <<EOF
#!/bin/sh
exec /usr/bin/gcc "\$@" -specs "$sr/lib/musl-gcc.specs" -mcmodel=large -fcf-protection=none -fno-stack-protector -fno-pic -fno-pie -mstack-protector-guard=global -idirafter "$uapi" -DCHIMERA_GUEST
EOF
		chmod +x "$gxx" "$gccw"
		python3 "$here/fix-llvm-redzone.py" --llvm-src "$llvm_src" --llvm-include "$out/include" \
			--archive-dir "$out/lib" --cxx "$gxx" --cc "$gccw" --tblgen "$tools_dir/bin/llvm-tblgen" \
			--list "$here/llvm-redzone-files.txt" --jobs "$jobs"
		touch "$out/.redzone-patched"
	fi
fi
ls "$out"/lib/libLLVM*.a >/dev/null 2>&1 || {
	echo "llvm: no static LLVM libraries in $out/lib" >&2
	exit 1
}
touch "$out/.chimera-built"
echo "llvm: ready $out ($(ls "$out"/lib/libLLVM*.a | wc -l) static libraries)"
