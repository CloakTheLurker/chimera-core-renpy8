#!/usr/bin/env bash
# Builds CPython 3.12.8 static for a flavour:
#   native -> build/host-python (the native reference's Python, and the build
#             tools)
#   guest  -> build/python-guest (musl, inside the sandbox)
# Usage: build-python.sh native|guest [-m <miniBox>]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/common.sh"
flavour="${1:-}"
shift || true
while getopts "m:" opt; do
	case "$opt" in m) minibox="$OPTARG" ;; *) exit 2 ;; esac
done
use_flavour "$flavour"

if [ "$flavour" = native ]; then
	iprefix="$root/build/host-python"
else
	iprefix="$root/build/python-guest"
fi
if [ -f "$iprefix/.built" ]; then
	echo "python($flavour): already built in $iprefix"
	exit 0
fi

src="$root/build/python-$flavour-src"
rm -rf "$src"; mkdir -p "$src"
tar -xJf "$deps/Python-3.12.8.tar.xz" -C "$src" --strip-components=1
{ echo "*static*"; cat "$here/Setup.stdlib"; } > "$src/Modules/Setup"

cat > "$src/config.site" <<'EOF'
ac_cv_file__dev_ptmx=no
ac_cv_file__dev_ptc=no
EOF

# zlib is in the prefix (build-deps built it there)
export CFLAGS="$CFLAGS -I$prefix/include"
export LDFLAGS="$LDFLAGS -L$prefix/lib"
# the guest toolchain links with -nostdlib, so name libgcc for its builtins
if [ "$flavour" = guest ]; then
	export LIBS="-lz -lgcc"
else
	export LIBS="-lz"
fi

(
	cd "$src"
	if [ "$flavour" = native ]; then
		CONFIG_SITE="$src/config.site" ./configure --prefix="$iprefix" --disable-shared --with-ensurepip=no --enable-ipv6
	else
		export CONFIG_SITE="$src/config.site"
		export PYTHON_FOR_BUILD="$root/build/host-python/bin/python3"
		./configure --host=x86_64-linux-musl --build=x86_64-pc-linux-gnu \
			--prefix="$iprefix" --disable-shared --with-ensurepip=no \
			--with-build-python="$root/build/host-python/bin/python3" --enable-ipv6
	fi
	# configure writes its own Setup.stdlib from Setup.stdlib.in (which lists
	# every extension as a shared .so); this core statically links only the
	# modules in Modules/Setup, marked *static* above, and the bootstrap set.
	printf '# Chimera: the static modules are listed in Modules/Setup\n' > Modules/Setup.stdlib
	: > Modules/Setup.local
	make -j"$jobs"
	make install
)
touch "$iprefix/.built"
# keep the headers and static library in the build folder: they are what
# Ren'Py's Cython modules and the core link against
echo "python($flavour): built -> $iprefix"
