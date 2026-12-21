#!/usr/bin/env bash
# Builds the C libraries Ren'Py needs, static, for one flavour.
# Usage: build-deps.sh native|guest [-m <miniBox>]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/common.sh"
flavour="${1:-}"
shift || true
while getopts "m:" opt; do
	case "$opt" in m) minibox="$OPTARG" ;; *) exit 2 ;; esac
done
use_flavour "$flavour"
if [ -f "$root/build/deps-$flavour/.built" ]; then
	echo "deps($flavour): already built in $root/build/deps-$flavour"
	exit 0
fi
BD="$root/build/deps-build/$flavour"
mkdir -p "$BD"

# tiny static pkg-config wrapper: pkg-config has no way to know a prefix when
# the .pc files use it, so the usual environment works; this wrapper only adds
# --static so private deps are named.
configure_package() { # <dir> <tag> <args...>
	local d="$1" tag="$2"; shift 2
	local log="$BD/$tag.log"
	echo "deps($flavour): $tag"
	if [ "$flavour" = guest ] && [ "$tag" != ffmpeg ]; then
		( cd "$d" && ./configure --host=x86_64-linux-musl --build=x86_64-pc-linux-gnu --prefix="$prefix" "$@" ) > "$log" 2>&1
	else
		# ffmpeg's configure takes --arch/--target-os and no --host
		( cd "$d" && ./configure --prefix="$prefix" "$@" ) > "$log" 2>&1
	fi
}

if [ ! -f "$prefix/lib/libz.a" ]; then
# ---- zlib -------------------------------------------------------------------
rm -rf "$BD/zlib"; mkdir -p "$BD/zlib"; tar -xzf "$deps/zlib-1.3.1.tar.gz" -C "$BD/zlib"
( cd "$BD/zlib/zlib-1.3.1" && CC="$CC" CFLAGS="$CFLAGS" ./configure --static --prefix="$prefix" && make -j"$jobs" && make install ) > "$BD/zlib.log" 2>&1

fi

if [ ! -f "$prefix/lib/libpng16.a" ]; then
# ---- libpng (needs zlib) ----------------------------------------------------
rm -rf "$BD/png"; mkdir -p "$BD/png"; tar -xzf "$deps/libpng-1.6.43.tar.gz" -C "$BD/png"
configure_package "$BD/png/libpng-1.6.43" png --disable-shared --disable-tools --disable-tests
( cd "$BD/png/libpng-1.6.43" && make -j"$jobs" && make install ) >> "$BD/png.log" 2>&1

fi

if [ ! -f "$prefix/lib/libjpeg.a" ]; then
# ---- libjpeg-turbo (no SIMD: the same picture on every CPU) -----------------
rm -rf "$BD/jpeg"; mkdir -p "$BD/jpeg"; tar -xzf "$deps/libjpeg-turbo-1.5.3.tar.gz" -C "$BD/jpeg"
( cd "$BD/jpeg/libjpeg-turbo-1.5.3" && cp /usr/share/misc/config.sub . 2>/dev/null || true )
configure_package "$BD/jpeg/libjpeg-turbo-1.5.3" jpeg --disable-shared --without-simd
( cd "$BD/jpeg/libjpeg-turbo-1.5.3" && make -j"$jobs" && make install ) >> "$BD/jpeg.log" 2>&1

fi

if [ ! -f "$prefix/lib/libwebp.a" ]; then
# ---- libwebp (no SIMD) ------------------------------------------------------
rm -rf "$BD/webp"; mkdir -p "$BD/webp"; tar -xzf "$deps/libwebp-1.3.2.tar.gz" -C "$BD/webp"
WEBP_CMAKE=(
	-DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF -DWEBP_ENABLE_SIMD=OFF
	-DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF
	-DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF
	-DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF
	-DCMAKE_POSITION_INDEPENDENT_CODE=OFF
	-DCMAKE_C_FLAGS="$CFLAGS"
)
if [ "$flavour" = guest ]; then
	export MINIBOX_SYSROOT="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
	[ -f "$MINIBOX_SYSROOT/lib/musl-gcc.specs" ] || export MINIBOX_SYSROOT="$minibox/build/meson-cpp/guest-sysroot"
	cmake -G Ninja -S "$BD/webp/libwebp-1.3.2" -B "$BD/webp/build" -DCMAKE_TOOLCHAIN_FILE="$here/guest-toolchain.cmake" "${WEBP_CMAKE[@]}" > "$BD/webp.log" 2>&1
else
	cmake -G Ninja -S "$BD/webp/libwebp-1.3.2" -B "$BD/webp/build" -DCMAKE_C_COMPILER="$CC" "${WEBP_CMAKE[@]}" > "$BD/webp.log" 2>&1
fi
ninja -C "$BD/webp/build" -j"$jobs" >> "$BD/webp.log" 2>&1
ninja -C "$BD/webp/build" install >> "$BD/webp.log" 2>&1

fi

if [ ! -f "$prefix/lib/libfreetype.a" ]; then
# ---- freetype ---------------------------------------------------------------
rm -rf "$BD/ft"; mkdir -p "$BD/ft"; tar -xzf "$deps/freetype-2.13.3.tar.gz" -C "$BD/ft"
( cd "$BD/ft/freetype-2.13.3" && patch -p1 --quiet < "$deps/freetype-otvalid.diff" )
configure_package "$BD/ft/freetype-2.13.3" freetype --disable-shared --with-harfbuzz=no --with-brotli=no --with-zlib=no --with-png=no
# freetype runs its 'apinames' helper while building: a host program, so
# name the host compiler (PATH's gcc is the guest wrapper)
( cd "$BD/ft/freetype-2.13.3" && make -j"$jobs" CCexe=/usr/bin/gcc && make install CCexe=/usr/bin/gcc ) >> "$BD/freetype.log" 2>&1

fi

if [ ! -f "$prefix/lib/libfribidi.a" ]; then
# ---- fribidi ----------------------------------------------------------------
rm -rf "$BD/fribidi"; mkdir -p "$BD/fribidi"; tar -xjf "$deps/fribidi-1.0.7.tar.bz2" -C "$BD/fribidi"
( cd "$BD/fribidi/fribidi-1.0.7" && cp /usr/share/misc/config.sub . 2>/dev/null || true )
configure_package "$BD/fribidi/fribidi-1.0.7" fribidi --disable-shared --disable-docs
( cd "$BD/fribidi/fribidi-1.0.7" && make -j"$jobs" && make install ) >> "$BD/fribidi.log" 2>&1

fi

if [ ! -f "$prefix/lib/libharfbuzz.a" ]; then
# ---- harfbuzz (with freetype) ----------------------------------------------
rm -rf "$BD/hb"; mkdir -p "$BD/hb"; tar -xJf "$deps/harfbuzz-8.0.1.tar.xz" -C "$BD/hb"
configure_package "$BD/hb/harfbuzz-8.0.1" harfbuzz --disable-shared \
	--with-libstdc++=no --with-glib=no --with-gobject=no --with-cairo=no \
	--with-chafa=no --with-icu=no --with-graphite2=no --with-freetype=yes \
	--with-uniscribe=no --with-gdi=no --with-directwrite=no --with-coretext=no
# harfbuzz builds test and utility programs in other folders by default; the
# core needs only src's library (and no guest executable can be linked here)
( cd "$BD/hb/harfbuzz-8.0.1" && make -C src -j"$jobs" noinst_PROGRAMS= && make -C src install noinst_PROGRAMS= ) >> "$BD/harfbuzz.log" 2>&1

fi

if [ ! -f "$prefix/lib/libSDL2.a" ]; then
# ---- SDL2 -------------------------------------------------------------------
rm -rf "$BD/sdl"; mkdir -p "$BD/sdl"; tar -xzf "$deps/SDL2-2.0.20.tar.gz" -C "$BD/sdl"
( cd "$BD/sdl/SDL2-2.0.20" && patch -p1 --quiet < "$root/patches/sdl2-chimera.diff" ) || {
	echo "deps: SDL2 patch failed" >&2; exit 1; }
SDLARGS=(
	--disable-shared --enable-static
	--disable-video-x11 --disable-video-wayland --disable-video-kmsdrm
	--disable-video-mir --disable-video-rpi --disable-video-vivante --disable-video-directfb
	--enable-video-dummy
	--disable-alsa --disable-pulseaudio --disable-esd --disable-arts --disable-nas --disable-sndio --disable-pipewire --disable-jack --disable-fusionsound --disable-oss
	--disable-ime --disable-ibus --disable-fcitx --disable-hidapi --disable-libudev --disable-dbus --disable-rpath
	--disable-cpuinfo --disable-loadso --disable-dlopen
)
configure_package "$BD/sdl/SDL2-2.0.20" sdl "${SDLARGS[@]}"
( cd "$BD/sdl/SDL2-2.0.20" && make -j"$jobs" && make install ) >> "$BD/sdl.log" 2>&1

fi

if [ ! -f "$prefix/lib/libSDL2_image.a" ]; then
# ---- SDL2_image (PNG, JPEG, WEBP; no AVIF/JXL/TIFF) -------------------------
rm -rf "$BD/sdlimg"; mkdir -p "$BD/sdlimg"; tar -xzf "$deps/SDL2_image-2.6.2.tar.gz" -C "$BD/sdlimg"
( cd "$BD/sdlimg/SDL2_image-2.6.2" && cp /usr/share/misc/config.sub . 2>/dev/null || true; autoreconf -fi >/dev/null 2>&1 || true )
configure_package "$BD/sdlimg/SDL2_image-2.6.2" sdlimg --disable-shared \
	--disable-imageio --disable-stb-image --disable-avif --disable-jxl --disable-lbm \
	--disable-pcx --disable-tif --disable-xcf --disable-qoi --enable-png --enable-jpg --enable-webp \
	--disable-png-shared --disable-jpg-shared --disable-webp-shared
( cd "$BD/sdlimg/SDL2_image-2.6.2" && make -j"$jobs" libSDL2_image.la && make install noinst_PROGRAMS= ) >> "$BD/sdlimg.log" 2>&1

fi

if [ ! -f "$prefix/lib/libassimp.a" ]; then
# ---- assimp (GLTF/STL only) -------------------------------------------------
if [ ! -f "$BD/assimp-src/.done" ]; then
	rm -rf "$BD/assimp-src"
	curl -fL --retry 3 -o "$BD/assimp.tar.gz" https://github.com/assimp/assimp/archive/refs/tags/v5.4.3.tar.gz
	mkdir -p "$BD/assimp-src"; tar -xzf "$BD/assimp.tar.gz" -C "$BD/assimp-src" --strip-components=1
	( cd "$BD/assimp-src" && patch -p1 --quiet < "$deps/assimp.diff" ) || true
	touch "$BD/assimp-src/.done"
fi
rm -rf "$BD/assimp-build"
ASSIMP_CMAKE=(
	-DCMAKE_INSTALL_PREFIX="$prefix"
	-DCMAKE_INSTALL_LIBDIR=lib
	-DCMAKE_CXX_STANDARD=17
	-DBUILD_SHARED_LIBS=OFF
	-DASSIMP_NO_EXPORT=ON
	-DASSIMP_BUILD_TESTS=OFF
	-DASSIMP_BUILD_ASSIMP_TOOLS=OFF
	-DASSIMP_BUILD_SAMPLES=OFF
	-DASSIMP_BUILD_ZLIB=OFF
	-DZLIB_INCLUDE_DIR="$prefix/include"
	-DZLIB_LIBRARY_REL="$prefix/lib/libz.a"
	-DZLIB_LIBRARY_DBG="$prefix/lib/libz.a"
	-DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF
	-DASSIMP_BUILD_GLTF_IMPORTER=ON
	-DASSIMP_BUILD_STL_IMPORTER=ON
	-DCMAKE_POSITION_INDEPENDENT_CODE=OFF
	-DCMAKE_CXX_FLAGS="$CXXFLAGS -Wno-unknown-pragmas"
)
if [ "$flavour" = guest ]; then
	export MINIBOX_SYSROOT="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
	[ -f "$MINIBOX_SYSROOT/lib/musl-gcc.specs" ] || export MINIBOX_SYSROOT="$minibox/build/meson-cpp/guest-sysroot"
	cmake -G Ninja -S "$BD/assimp-src" -B "$BD/assimp-build" -DCMAKE_TOOLCHAIN_FILE="$here/guest-toolchain.cmake" "${ASSIMP_CMAKE[@]}" > "$BD/assimp.log" 2>&1
else
	cmake -G Ninja -S "$BD/assimp-src" -B "$BD/assimp-build" -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_C_COMPILER="$CC" "${ASSIMP_CMAKE[@]}" > "$BD/assimp.log" 2>&1
fi
ninja -C "$BD/assimp-build" -j "$jobs" >> "$BD/assimp.log" 2>&1
ninja -C "$BD/assimp-build" install >> "$BD/assimp.log" 2>&1

fi

if [ ! -f "$prefix/lib/libavcodec.a" ]; then
# ---- ffmpeg (audio/video decoding, no SIMD or runtime CPU detection) --------
rm -rf "$BD/ffmpeg"; mkdir -p "$BD/ffmpeg"; tar -xzf "$deps/ffmpeg-4.3.1.tar.gz" -C "$BD/ffmpeg"
( cd "$BD/ffmpeg/ffmpeg-4.3.1" && patch -p1 --quiet < "$deps/ffmpeg-4.3.1-ff_seek_frame_binary.diff" )
FFARGS=(
	--prefix="$prefix" --arch=x86_64 --target-os=linux
	--cc="$CC" --cxx="$CXX" --ld="$CC" --ar="$AR" --ranlib="$RANLIB" --strip="$STRIP" --nm="$NM"
	--extra-cflags="$CFLAGS" --extra-ldflags="$LDFLAGS"
	--enable-pic --enable-static --disable-shared
	--disable-all --disable-everything --disable-programs --disable-doc --disable-debug
	--disable-network --disable-asm --disable-inline-asm --disable-runtime-cpudetect --disable-autodetect
	--disable-iconv --disable-lzma --disable-bzlib --disable-zlib --disable-libxcb --disable-xlib --disable-sdl2
	--disable-pthreads --disable-w32threads --disable-os2threads
	--enable-avcodec --enable-avformat --enable-swresample --enable-swscale --enable-avutil
	--enable-demuxer=ogg --enable-demuxer=wav --enable-demuxer=flac --enable-demuxer=mp3
	--enable-demuxer=matroska --enable-demuxer=mov --enable-demuxer=avi --enable-demuxer=au
	--enable-decoder=vorbis --enable-decoder=opus --enable-decoder=flac --enable-decoder=mp3
	--enable-decoder=mp3float --enable-decoder=mp3on4 --enable-decoder=mp3on4float
	--enable-decoder=pcm_s16le --enable-decoder=pcm_s16be --enable-decoder=pcm_u8 --enable-decoder=pcm_u16le
	--enable-decoder=pcm_u16be --enable-decoder=pcm_s8 --enable-decoder=pcm_u32le --enable-decoder=pcm_u32be
	--enable-decoder=pcm_s24le --enable-decoder=pcm_s24be --enable-decoder=pcm_f32le --enable-decoder=pcm_f32be
	--enable-decoder=pcm_dvd --enable-decoder=theora --enable-decoder=vp3 --enable-decoder=vp8 --enable-decoder=vp9
	--enable-decoder=mpeg4 --enable-decoder=mpeg1video --enable-decoder=mpeg2video --enable-decoder=mpegvideo
	--enable-decoder=msmpeg4v1 --enable-decoder=msmpeg4v2 --enable-decoder=msmpeg4v3
	--enable-parser=mpegaudio --enable-parser=mpegvideo --enable-parser=mpeg4video --enable-parser=vp3 --enable-parser=vp8 --enable-parser=vp9
)
FFCROSS=()
[ "$flavour" = guest ] && FFCROSS=(--enable-cross-compile)
configure_package "$BD/ffmpeg/ffmpeg-4.3.1" ffmpeg "${FFCROSS[@]}" "${FFARGS[@]}"
( cd "$BD/ffmpeg/ffmpeg-4.3.1" && make -j"$jobs" && make install ) >> "$BD/ffmpeg.log" 2>&1

fi

echo "deps($flavour): done -> $prefix"
mkdir -p "$root/build/deps-$flavour"
touch "$root/build/deps-$flavour/.built"
echo "deps($flavour): done"
