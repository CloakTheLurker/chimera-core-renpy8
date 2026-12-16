#!/usr/bin/env python3
"""Recompiles the LLVM 18.1.8 guest objects that use the red zone with the
miniBox guest flags, replacing them in the prebuilt Alpine archives.

The Alpine llvm18-static archive was compiled without -mno-red-zone; miniBox's
check-wbx refuses red-zone operands (memory below rsp does not survive a fault
on Windows). The source is the pinned LLVM 18.1.8 tree; the TableGen headers
for X86 are generated with llvm-tblgen 18.1.8.
"""
import argparse, concurrent.futures, os, subprocess, time, shutil, tempfile

X86_GEN = [
    ("X86GenAsmMatcher.inc", ["-gen-asm-matcher"]),
    ("X86GenAsmWriter.inc", ["-gen-asm-writer"]),
    ("X86GenAsmWriter1.inc", ["-gen-asm-writer", "-asmwriternum=1"]),
    ("X86GenCallingConv.inc", ["-gen-callingconv"]),
    ("X86GenDAGISel.inc", ["-gen-dag-isel"]),
    ("X86GenDisassemblerTables.inc", ["-gen-disassembler"]),
    ("X86GenCompressEVEXTables.inc", ["-gen-x86-compress-evex-tables"]),
    ("X86GenFastISel.inc", ["-gen-fast-isel"]),
    ("X86GenGlobalISel.inc", ["-gen-global-isel"]),
    ("X86GenInstrInfo.inc", ["-gen-instr-info", "-instr-info-expand-mi-operand-info=0"]),
    ("X86GenMnemonicTables.inc", ["-gen-x86-mnemonic-tables", "-asmwriternum=1"]),
    ("X86GenRegisterBank.inc", ["-gen-register-bank"]),
    ("X86GenRegisterInfo.inc", ["-gen-register-info"]),
    ("X86GenSubtargetInfo.inc", ["-gen-subtarget"]),
    ("X86GenFoldTables.inc", ["-gen-x86-fold-tables", "-asmwriternum=1"]),
]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--llvm-src", required=True, help="llvm-project source root (contains llvm/)")
    ap.add_argument("--llvm-include", required=True, help="installed LLVM include directory")
    ap.add_argument("--archive-dir", required=True, help="directory of libLLVM*.a to patch")
    ap.add_argument("--cxx", required=True, help="guest C++ compiler wrapper")
    ap.add_argument("--cc", default="", help="guest C compiler wrapper (defaults to cxx with g++ changed to gcc)")
    ap.add_argument("--tblgen", required=True, help="llvm-tblgen 18.1.8 executable")
    ap.add_argument("--list", required=True, help="llvm-redzone-files.txt")
    ap.add_argument("--config-h", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "llvm-guest-config.h"),
                    help="generated LLVM config.h for the guest (private include)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args()

    llvm = os.path.join(args.llvm_src, "llvm")
    jobs = []
    with open(args.list, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            arch, obj, rel = line.split()
            jobs.append((arch, obj, os.path.join(llvm, rel)))
    tmp = tempfile.mkdtemp(prefix="llvm-rz-")
    gen = os.path.join(tmp, "gen")
    cfg = os.path.join(tmp, "cfg")
    objdir = os.path.join(tmp, "obj")
    os.makedirs(os.path.join(cfg, "llvm", "Config"))
    os.makedirs(gen); os.makedirs(objdir)
    shutil.copyfile(args.config_h, os.path.join(cfg, "llvm", "Config", "config.h"))
    if not args.cc:
        args.cc = args.cxx.replace("g++", "gcc")
    try:
        common = ["-I", os.path.join(llvm, "lib", "Target", "X86"),
                  "-I", os.path.join(llvm, "include"),
                  "-I", os.path.join(llvm, "lib", "Target")]
        for name, mode in X86_GEN:
            subprocess.run([args.tblgen] + mode + common +
                           [os.path.join(llvm, "lib", "Target", "X86", "X86.td"),
                            "-o", os.path.join(gen, name)], check=True)
        incs = ["-I" + cfg, "-I" + gen, "-I" + args.llvm_include, "-I" + os.path.join(llvm, "include"),
                "-I" + os.path.join(llvm, "lib", "Target", "X86"),
                "-I" + os.path.join(llvm, "lib", "Target", "X86", "GISel"),
                "-I" + os.path.join(llvm, "lib", "Target", "X86", "MCTargetDesc")]
        flags_cxx = [args.cxx, "-std=c++17", "-O0", "-g0", "-DNDEBUG", "-D_GNU_SOURCE",
                     "-D__STDC_CONSTANT_MACROS", "-D__STDC_FORMAT_MACROS", "-D__STDC_LIMIT_MACROS"] + incs
        flags_c = [args.cc, "-std=gnu11", "-O0", "-g0", "-DNDEBUG", "-D_GNU_SOURCE"] + incs

        def build(job):
            arch, obj, src = job
            d = os.path.join(objdir, arch)
            os.makedirs(d, exist_ok=True)
            outp = os.path.join(d, obj)
            t = time.time()
            flags = flags_c if src.endswith(".c") else flags_cxx
            r = subprocess.run(flags + ["-c", src, "-o", outp], capture_output=True, text=True)
            return job, outp, r.returncode, r.stdout + r.stderr, time.time() - t

        fail = 0
        done = 0
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
            for job, outp, rc, err, dt in ex.map(build, jobs):
                done += 1
                if rc != 0:
                    fail += 1
                    print("FAIL %s %s: %s" % (job[0], job[1], err[:1000]), flush=True)
                else:
                    print("  [%d/%d] %.1fs %s %s" % (done, len(jobs), dt, job[0], job[1]), flush=True)
        if fail:
            raise SystemExit("fix-llvm-redzone: %d compilations failed" % fail)
        by_arch = {}
        for arch, obj, src in jobs:
            by_arch.setdefault(arch, []).append(os.path.join(objdir, arch, obj))
        for arch, objs in sorted(by_arch.items()):
            lib = os.path.join(args.archive_dir, arch)
            if not os.path.isfile(lib):
                raise SystemExit("fix-llvm-redzone: missing " + lib)
            subprocess.run(["ar", "r", lib] + objs, check=True)
            print("patched", arch, len(objs))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
