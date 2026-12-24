#!/usr/bin/env python3
"""Builds runtime_pak.bin: the Python standard library and Ren'Py's pure
Python modules (as .pyc), Ren'Py's common scripts and assets, and the two
pure Python packages Ren'Py imports (six and ecdsa), in one compressed archive.

Usage: build_runtime.py <host-python-prefix> <renpy-src> <deps-dir> <out.bin>

Set RENPY_SDK to the Ren'Py 8.5 SDK matching the pin: its precompiled
renpy/common/*.rpyc and *.rpymc are included beside the sources (after
checking the source files match byte for byte and the compiled digest
matches), so the engine does not recompile the common scripts on every
start. Stale optional .rpymc files are omitted and the engine compiles
their source in memory.
"""
import os, re, sys, zlib, hashlib, struct, py_compile, tempfile, zipfile

py_prefix, src, deps, out = sys.argv[1:5]
sdk = os.environ.get("RENPY_SDK", "")
sdk_common = os.path.join(sdk, "renpy", "common") if sdk else ""
if not sdk_common or not os.path.isdir(sdk_common):
    raise SystemExit("build_runtime: set RENPY_SDK to a Ren'Py 8.5 SDK directory (its renpy/common has the precompiled scripts)")
entries = {}

# Ren'Py stores md5(source + RPYC_MAGIC) in the last 16 bytes of a .rpyc;
# only compiled copies whose digest matches the source are usable.
_m = re.search(rb'^RPYC_MAGIC = b"([^"]*)"', open(os.path.join(src, "renpy", "script.py"), "rb").read(), re.M)
if not _m:
    raise SystemExit("build_runtime: RPYC_MAGIC not found in renpy/script.py")
RPYC_MAGIC = _m.group(1)

def compiled_matches(data, path):
    blob = open(path, "rb").read()
    return hashlib.md5(data + RPYC_MAGIC).digest() == blob[-16:], blob

def add(key, data):
    entries[key] = data

# ---- start from a clean copy of the stdlib ---------------------------------
stdlib = os.path.join(py_prefix, "lib", "python3.12")
skip_dirs = {"test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip",
             "pydoc_data", "lib2to3", "site-packages", "__pycache__", "turtledemo"}
tmp = tempfile.mkdtemp()
for root, dirs, files in os.walk(stdlib):
    relroot = os.path.relpath(root, stdlib).replace("\\", "/")
    if relroot == ".":
        relroot = ""
    if relroot.split("/")[0] in skip_dirs:
        dirs[:] = []
        continue
    dirs.sort()
    for name in sorted(files):
        if not name.endswith(".py"):
            continue
        if name == "site.py":
            continue
        full = os.path.join(root, name)
        rel = (relroot + "/" + name) if relroot else name
        key = "py/lib/python3.12/" + rel[:-3] + ".pyc"
        cfile = os.path.join(tmp, "cpu" + str(len(entries)) + ".pyc")
        try:
            py_compile.compile(full, cfile=cfile, dfile="/" + key, doraise=False,
                               invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
            add(key, open(cfile, "rb").read())
        except Exception:
            pass

# Ren'Py asks site whether this is an official build; site itself is not
# started by the embedded interpreter, so importing it gives only this flag.
add("py/lib/python3.12/site.py", b"# Chimera core: the site module, reduced to what Ren'Py reads.\nrenpy_build_official = True\n")

# ---- the pure-Python packages Ren'Py needs ---------------------------------
sp = "py/lib/python3.12/site-packages/"
wheels = {
    "six-1.17.0.whl": ["six.py"],
    "ecdsa-0.19.2.whl": ["ecdsa/"],
}
for whl, prefixes in wheels.items():
    path = os.path.join(deps, whl)
    if not os.path.exists(path):
        raise SystemExit("missing wheel " + path)
    with zipfile.ZipFile(path) as z:
        for info in z.infolist():
            if info.is_dir():
                continue
            if not any(info.filename == p or info.filename.startswith(p) for p in prefixes):
                continue
            if not info.filename.endswith(".py"):
                continue
            content = z.read(info)
            rel = info.filename[:-3] + ".pyc"
            cfile = os.path.join(tmp, "cpu" + str(len(entries)) + ".pyc")
            open(cfile + ".src", "wb").write(content)
            py_compile.compile(cfile + ".src", cfile=cfile, dfile="/" + sp + rel, doraise=True,
                               invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
            add(sp + rel, open(cfile, "rb").read())

# ---- Ren'Py: pure Python, common scripts and assets ------------------------
rp = os.path.join(src, "renpy")
for root, dirs, files in os.walk(rp):
    dirs[:] = sorted(d for d in dirs if d != "__pycache__" and not d.startswith("."))
    relroot = os.path.relpath(root, src).replace("\\", "/")
    in_common = relroot == "renpy/common" or relroot.startswith("renpy/common/")
    for name in sorted(files):
        if name.endswith((".pyc", ".pyo", ".so", ".pyd", ".pyx", ".pxd", ".pyi", ".rpyc", ".rpymc")):
            continue
        full = os.path.join(root, name)
        rel = os.path.relpath(full, src).replace("\\", "/")
        if name.endswith(".py") or in_common:
            data = open(full, "rb").read()
            if name.endswith(".py") and not in_common:
                # Ren'Py's pure Python modules are imported on every start;
                # ship them as compiled bytecode so Python does not compile
                # their source in memory each time.
                key = rel[:-3] + ".pyc"
                cfile = os.path.join(tmp, "crp" + str(len(entries)) + ".pyc")
                try:
                    py_compile.compile(full, cfile=cfile, dfile="/" + rel,
                                       doraise=False,
                                       invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
                    add(key, open(cfile, "rb").read())
                    continue
                except Exception:
                    pass
            add(rel, data)
            if in_common and name.endswith((".rpy", ".rpym")):
                sub = rel[len("renpy/common/"):]
                sdk_src = os.path.join(sdk_common, sub)
                sdk_comp = sdk_src + "c"
                if not os.path.isfile(sdk_src):
                    raise SystemExit("build_runtime: the SDK has no renpy/common/" + sub)
                if open(sdk_src, "rb").read() != data:
                    raise SystemExit("build_runtime: the SDK's renpy/common/" + sub + " does not match the pinned Ren'Py source")
                if os.path.isfile(sdk_comp):
                    ok, blob = compiled_matches(data, sdk_comp)
                    if ok:
                        add(rel + "c", blob)
                    elif name.endswith(".rpy"):
                        raise SystemExit("build_runtime: the SDK's compiled renpy/common/" + sub + "c is stale")
                    # a stale optional .rpymc is omitted; the engine compiles
                    # the source in memory (the runtime archive is read-only)
                elif name.endswith(".rpy"):
                    raise SystemExit("build_runtime: the SDK has no compiled copy of renpy/common/" + sub)
                # a few optional .rpym modules are not shipped compiled by
                # the SDK; their source is in the archive and compiles if
                # a game asks for them
            elif in_common and name.endswith("_ren.py"):
                # Ren'Py compiles foo_ren.py to foo.rpyc beside it. The SDK
                # ships those compiled copies under the shortened name.
                sub = rel[len("renpy/common/"):]
                sdk_src = os.path.join(sdk_common, sub)
                if not os.path.isfile(sdk_src):
                    raise SystemExit("build_runtime: the SDK has no renpy/common/" + sub)
                if open(sdk_src, "rb").read() != data:
                    raise SystemExit("build_runtime: the SDK's renpy/common/" + sub + " does not match the pinned Ren'Py source")
                sdk_comp = sdk_src[:-7] + ".rpyc"
                if os.path.isfile(sdk_comp):
                    ok, blob = compiled_matches(data, sdk_comp)
                    if ok:
                        add(rel[:-7] + ".rpyc", blob)

# renpy.py, the entry script
add("renpy.py", open(os.path.join(src, "renpy.py"), "rb").read())

# ---- write the archive -----------------------------------------------------
keys = sorted(entries)
items = []
for k in keys:
    data = entries[k]
    comp = zlib.compress(data, 9)
    if len(comp) >= len(data):
        comp = data
    items.append((k.encode("ascii"), comp, len(data)))

header_len = 12 + sum(2 + len(k) + 12 for k, _, _ in items)
offsets = []
pos = header_len
for k, comp, usize in items:
    offsets.append(pos)
    pos += len(comp)

with open(out, "wb") as f:
    f.write(b"CHPAK1\0\0")
    f.write(struct.pack("<I", len(items)))
    for (k, comp, usize), off in zip(items, offsets):
        f.write(struct.pack("<H", len(k)))
        f.write(k)
        f.write(struct.pack("<III", off, len(comp), usize))
    for k, comp, usize in items:
        f.write(comp)

print("runtime pak: %d files, %d bytes" % (len(items), os.path.getsize(out)))
