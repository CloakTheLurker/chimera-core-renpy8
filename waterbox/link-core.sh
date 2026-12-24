#!/usr/bin/env bash
# Links the core from everything the other build scripts produced:
#
#   native  build/native/run-native: the native reference (glibc), run-native.c
#           driving the same core with the sandbox's math (make-native-libm.sh);
#   guest   build/guest/core.wbx: the sandbox core (miniBox musl), checked by
#           check-wbx.sh, and build/guest/run-wbx driving it in the sandbox.
#
# Usage: link-core.sh native|guest -m <miniBox checkout>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
source "$here/common.sh"
flavour="${1:-}"
shift || true
minibox="${MINIBOX_DIR:-}"
while getopts "m:" opt; do
	case "$opt" in m) minibox="$OPTARG" ;; *) exit 2 ;; esac
done
[ -n "$minibox" ] || { echo "link-core: pass -m <miniBox checkout>" >&2; exit 2; }
minibox="$(cd "$minibox" && pwd)"
use_flavour "$flavour"

out="$root/build/$flavour"
mkdir -p "$out"
log="$root/build/link-$flavour.log"
: > "$log"

[ -f "$root/build/runtime_pak.bin" ] || { echo "link-core: build/runtime_pak.bin is missing (run build_runtime.py)" >&2; exit 1; }
[ -f "$root/build/renpy-$flavour/librenpy.a" ] || { echo "link-core: run build-renpy.sh $flavour first" >&2; exit 1; }

# ---- the runtime archive as an object ----------------------------------------
cat > "$root/build/runtime_pak.S" <<EOF
.section .rodata
.balign 16
.globl chimera_runtime_pak_start
.globl chimera_runtime_pak_end
chimera_runtime_pak_start:
.incbin "$root/build/runtime_pak.bin"
chimera_runtime_pak_end:
EOF
"$CC" $CFLAGS -c "$root/build/runtime_pak.S" -o "$out/runtime_pak.o"

# ---- the core's own sources --------------------------------------------------
if [ "$flavour" = native ]; then
	pyinc="$root/build/host-python/include/python3.12"
	kitinc="-I$here/native-shim -I$minibox/source/guest/include -I$minibox/extern/jsmn"
else
	pyinc="$root/build/python-guest/include/python3.12"
	kitinc="-I$minibox/extern/emulibc -I$minibox/source/guest/include -I$minibox/extern/jsmn -I$here/guest-compat"
fi
coreflags="-O2 -g0 -std=gnu++17 -fwrapv -fno-strict-aliasing -ffp-contract=off -fcf-protection=none -I$root/module/chimera -I$root/waterbox/gl-bridge -I$minibox/source/gl -I$pyinc $kitinc -I$prefix/include"
for f in chimera_core.cpp chimera_vfs.cpp chimera_wbx.cpp; do
	"$CXX" $coreflags -c "$root/module/chimera/$f" -o "$out/${f%.cpp}.o" >> "$log" 2>&1 || {
		grep -n "error:" "$log" | head -20 >&2; tail -20 "$log" >&2
		echo "link-core: compiling $f failed" >&2; exit 1; }
done
"$CXX" $coreflags -c "$root/waterbox/gl-bridge/gl-bridge-guest.cpp" -o "$out/gl-bridge-guest.o" >> "$log" 2>&1 || {
	grep -n "error:" "$log" | head -20 >&2; tail -20 "$log" >&2
	echo "link-core: compiling gl-bridge-guest.cpp failed" >&2; exit 1; }

# the linker --wrap list: every libc call the virtual disk or its clock replaces
wrapflags="$out/wrap-flags"
nm -g --defined-only "$out/chimera_vfs.o" | awk '$3 ~ /^__wrap_/ { print "-Wl,--wrap=" substr($3, 8) }' | sort -u > "$wrapflags"
echo "-Wl,--wrap=dlopen" >> "$wrapflags"
echo "-Wl,--wrap=dlsym" >> "$wrapflags"
echo "-Wl,--wrap=dlclose" >> "$wrapflags"
# the GPU bridge replaces OSMesa's context and GL lookup when a project asks
for f in OSMesaCreateContextAttribs OSMesaMakeCurrent OSMesaDestroyContext OSMesaGetProcAddress; do
	echo "-Wl,--wrap=$f" >> "$wrapflags"
done
if [ "$flavour" = guest ]; then
	# chimera_core.cpp bridges the two std::call_once ABIs in the guest link
	echo "-Wl,--wrap=__once_proxy" >> "$wrapflags"
	echo "-Wl,--wrap=_ZSt27__set_once_functor_lock_ptrPSt11unique_lockISt5mutexE" >> "$wrapflags"
fi

prefix_libs=(
	"$prefix/lib/libSDL2.a" "$prefix/lib/libSDL2_image.a"
	"$prefix/lib/libfreetype.a" "$prefix/lib/libharfbuzz.a" "$prefix/lib/libfribidi.a"
	"$prefix/lib/libpng16.a" "$prefix/lib/libjpeg.a" "$prefix/lib/libwebp.a"
	"$prefix/lib/libavformat.a" "$prefix/lib/libavcodec.a" "$prefix/lib/libavutil.a"
	"$prefix/lib/libswresample.a" "$prefix/lib/libswscale.a" "$prefix/lib/libassimp.a"
	"$prefix/lib/libz.a"
)
for l in "${prefix_libs[@]}"; do
	[ -f "$l" ] || { echo "link-core: missing $l (deps for $flavour not built)" >&2; exit 1; }
done

llvm_libs() {
	local dir="$root/build/llvm-$flavour/lib"
	ls "$dir"/libLLVM*.a > /dev/null 2>&1 || { echo "link-core: no LLVM in $dir (run build-llvm.sh $flavour)" >&2; exit 1; }
	# The same modules Mesa asks for (X86 only: no other target's code or red
	# zone is linked, and Debuginfod/curl is never used by llvmpipe)
	local cfg="$root/build/llvm-native/bin/llvm-config"
	"$cfg" --link-static --libs bitwriter core engine executionengine instcombine \
		mcdisassembler mcjit native scalaropts transformutils coroutines lto |
		tr ' ' '\n' | sed -n 's/^-l//p' | while read -r name; do
		local f="$dir/lib$name.a"
		[ -f "$f" ] && echo "$f"
	done | sort -u
	# the native conda LLVM was built with Intel JIT events (Alpine's was not)
	[ -f "$dir/libLLVMIntelJITEvents.a" ] && echo "$dir/libLLVMIntelJITEvents.a"
}
mesa_parts() {
	local dir="$root/build/mesa/$1"
	local target
	target="$(find "$dir/src/gallium/targets/osmesa" -name target.c.o 2>/dev/null | head -1)"
	[ -n "$target" ] || { echo "link-core: no Mesa in $dir (run setup-mesa.sh)" >&2; exit 1; }
	echo "$target"
	find "$dir" -name '*.a' | sort
}

case "$flavour" in
	native)
		[ -f "$root/build/native-libm/libchimera-m.a" ] || bash "$here/make-native-libm.sh" "$minibox"
		gcc -O2 -g -I"$here" -c -o "$out/run-native.o" "$here/run-native.c"
		gcc -O2 -c -o "$out/jit-symbols.o" "$here/jit-symbols.c"
		cat "$wrapflags" "$root/build/native-libm/wrap-flags" | sort -u > "$out/all-wrap-flags"
		mapfile -t wflags < "$out/all-wrap-flags"
		mapfile -t mcpp < <(mesa_parts build-native)
		mapfile -t llibs < <(llvm_libs)
		zstd_lib=()
		[ -f "$root/build/llvm-deps/native/libzstd.a" ] && zstd_lib=("$root/build/llvm-deps/native/libzstd.a")
		g++ -no-pie -o "$out/run-native" "$out/run-native.o" "$out/jit-symbols.o" "$out/runtime_pak.o" \
			"$out/chimera_core.o" "$out/chimera_vfs.o" "$out/chimera_wbx.o" "$out/gl-bridge-guest.o" \
			-Wl,--start-group \
			"$root/build/renpy-native/librenpy.a" \
			"$root/build/host-python/lib/libpython3.12.a" \
			"${prefix_libs[@]}" "${mcpp[@]}" "${llibs[@]}" "${zstd_lib[@]}" \
			"$root/build/native-libm/libchimera-m.a" \
			-Wl,--end-group \
			"${wflags[@]}" \
			-lpthread -ldl -lm > "$log" 2>&1 || {
			grep -n "undefined\|error" "$log" | head -30 >&2; tail -20 "$log" >&2
			echo "link-core: native link failed ($log)" >&2; exit 1; }
		echo "link-core: $out/run-native"
		;;
	guest)
		mb_cpp="$minibox/build/meson-cpp"
		sr="${CHIMERA_GUEST_SYSROOT:-$root/build/guest-sysroot}"
		[ -f "$sr/lib/musl-gcc.specs" ] || sr="$mb_cpp/guest-sysroot"
		/usr/bin/gcc -specs "$sr/lib/musl-gcc.specs" -O2 -mcmodel=large -mno-red-zone -mstack-protector-guard=global \
			-fno-stack-protector -fno-pic -fno-pie -fcf-protection=none -c -o "$out/jit-symbols.o" "$here/jit-symbols.c"
		mapfile -t wflags < "$wrapflags"
		mapfile -t mcpp < <(mesa_parts build-guest2)
		mapfile -t llibs < <(llvm_libs)
		zstd_lib=()
		[ -f "$root/build/llvm-deps/guest/libzstd.a" ] && zstd_lib=("$root/build/llvm-deps/guest/libzstd.a")
		/usr/bin/g++ -specs "$sr/lib/musl-gcc.specs" -static -no-pie \
			-Wl,--eh-frame-hdr -Wl,-O2 -Wl,--no-relax -Wl,--strip-debug -Wl,-z,stack-size=8388608 \
			-T "$minibox/source/guest/linkscript.T" \
			-Wl,-u,pthread_mutexattr_init -Wl,-u,pthread_mutexattr_settype -Wl,-u,pthread_mutexattr_destroy \
			-Wl,-u,pthread_once -Wl,-u,pthread_cond_wait -Wl,-u,pthread_cond_broadcast -Wl,-u,pthread_key_create \
			-o "$out/core.wbx.tmp" \
			"$out/runtime_pak.o" "$out/chimera_core.o" "$out/chimera_vfs.o" "$out/chimera_wbx.o" "$out/gl-bridge-guest.o" \
			-Wl,--start-group \
			"$root/build/renpy-guest/librenpy.a" \
			"$root/build/python-guest/lib/libpython3.12.a" \
			"${prefix_libs[@]}" "${mcpp[@]}" "${llibs[@]}" "${zstd_lib[@]}" \
			-Wl,--end-group \
			-Wl,--whole-archive "$mb_cpp/source/guest/cxxglue.c.o" "$mb_cpp/source/guest/emulibc.c.o" -Wl,--no-whole-archive \
			"$out/jit-symbols.o" \
			"${wflags[@]}" \
			-L"$sr/lib" -lstdc++ -lm -lgcc -lgcc_eh -lc > "$log" 2>&1 || {
			grep -n "undefined\|error" "$log" | head -30 >&2; tail -20 "$log" >&2
			echo "link-core: guest link failed ($log)" >&2; exit 1; }
		python3 "$minibox/source/guest/wbx-tp-rewrite.py" "$out/core.wbx.tmp"
		sh "$minibox/source/guest/check-wbx.sh" "$out/core.wbx.tmp" > "$out/check-wbx.log" 2>&1 || {
			cat "$out/check-wbx.log" >&2; echo "link-core: check-wbx refused core.wbx" >&2; exit 1; }
		mv "$out/core.wbx.tmp" "$out/core.wbx"
		mbhost="$minibox/build/meson-linux/source/host"
		# host binary: use the host compiler, not the guest wrapper in $tools
		/usr/bin/gcc -O2 -g -Wall -o "$out/run-wbx" "$here/run-wbx.c" -I"$here" -I"$minibox/source/host" \
			"$mbhost/libminiboxhost.so" -Wl,-rpath,"$mbhost" > "$log" 2>&1 || {
			cat "$log" >&2; echo "link-core: run-wbx compile failed" >&2; exit 1; }
		echo "link-core: $out/core.wbx ($(du -h "$out/core.wbx" | cut -f1)), $out/run-wbx"
		;;
esac
