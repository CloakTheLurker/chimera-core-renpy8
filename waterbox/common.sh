#!/usr/bin/env bash
# Shared settings for the core's build scripts. Source this file.
set -euo pipefail
# Windows' PATH arrives in WSL (and in any shell started from Windows);
# keep only the Linux tools so a libtool.exe or perl.exe cannot be picked.
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$HOME/.local/bin"

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"
deps="${CHIMERA_DEPS_DIR:-$root/build/deps}"
minibox="${MINIBOX_DIR:-/mnt/c/chimera-csx/extern/chimera-common-minibox}"

# make the compilers for one flavour and export the variables its configure
# scripts and makefiles expect
use_flavour() {
	flavour="$1"
	case "$flavour" in
	native | guest) ;;
	*) echo "flavour must be native or guest" >&2; exit 2 ;;
	esac
	prefix="$root/build/install/$flavour"
	mkdir -p "$prefix"
	tools="$root/build/tools/$flavour"
	mkdir -p "$tools"

	if [ "$flavour" = guest ]; then
		sr="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
		[ -f "$sr/lib/musl-gcc.specs" ] || sr="$minibox/build/meson-cpp/guest-sysroot"
		[ -f "$sr/lib/musl-gcc.specs" ] || { echo "guest sysroot missing: $sr" >&2; exit 1; }
		gccver="$(basename "$(ls -d "$sr"/include/c++/* | head -1)")"
		# Kernel uapi headers (linux/input.h, linux/joystick.h, ...) are not
		# part of musl; expose the host's kernel headers as a last-resort
		# include path after the sysroot, as setup-mesa.sh does.
		uapi="$root/build/guest-uapi"
		export CHIMERA_UAPI="$uapi"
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
		cat > "$tools/gcc" <<EOF
#!/bin/sh
exec /usr/bin/gcc "\$@" -specs "$sr/lib/musl-gcc.specs" -mcmodel=large -fcf-protection=none -fno-stack-protector -fno-pic -fno-pie -mstack-protector-guard=global -idirafter "$uapi" -DCHIMERA_GUEST
EOF
		cat > "$tools/g++" <<EOF
#!/bin/sh
exec /usr/bin/g++ "\$@" -specs "$sr/lib/musl-gcc.specs" -mcmodel=large -fcf-protection=none -fno-stack-protector -fno-pic -fno-pie -mstack-protector-guard=global -idirafter "$uapi" -DCHIMERA_GUEST -fexceptions -isystem "$sr/include/c++/$gccver" -isystem "$sr/include/c++/$gccver/x86_64-linux-musl"
EOF
		chmod +x "$tools/gcc" "$tools/g++"
		export CHIMERA_GUEST_TOOLS="$tools"
		export CC="$tools/gcc" CXX="$tools/g++"
		export CFLAGS="-O2 -g0 -fwrapv -fno-strict-aliasing -ffp-contract=off"
		export CXXFLAGS="$CFLAGS"
		export AR=ar RANLIB=ranlib STRIP=strip NM=nm
		export ac_cv_header_libunwind_h=no
	else
		export CC=gcc CXX=g++
		export CFLAGS="-O2 -g0 -fwrapv -fno-strict-aliasing -ffp-contract=off -fcf-protection=none"
		export CXXFLAGS="$CFLAGS"
		export AR=ar RANLIB=ranlib STRIP=strip NM=nm
		export ac_cv_header_libunwind_h=no
	fi
	export CPPFLAGS="-I$prefix/include"
	export LDFLAGS="-L$prefix/lib"
	export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
	export PKG_CONFIG_PATH="$prefix/lib/pkgconfig"
	export PATH="$tools:$prefix/bin:$PATH"
	jobs="${JOBS:-$(nproc)}"
}

unpack() { # unpack <tarball> <destination parent>, removes destination first
	local tar="$1" dest="$2"
	rm -rf "$dest"
	tar -xaf "$tar" -C "$(dirname "$dest")"
}

src_dir() { # src_dir <tarball> -> unpacked dir name given the tarball's topdir
	local tar="$1"
	case "$(basename "$tar")" in
	Python-*) echo "Python-3.12.8" ;;
	zlib-*) echo "zlib-1.3.1" ;;
	libpng-*) echo "libpng-1.6.43" ;;
	libjpeg-turbo-*) echo "libjpeg-turbo-1.5.3" ;;
	libwebp-*) echo "libwebp-1.3.2" ;;
	freetype-*) echo "freetype-2.13.3" ;;
	fribidi-*) echo "fribidi-1.0.7" ;;
	harfbuzz-*) echo "harfbuzz-8.0.1" ;;
	SDL2-2.0.20*) echo "SDL2-2.0.20" ;;
	SDL2_image-*) echo "SDL2_image-2.6.2" ;;
	ffmpeg-*) echo "ffmpeg-4.3.1" ;;
	assimp-*) echo "assimp-5.4.3" ;;
	esac
}
