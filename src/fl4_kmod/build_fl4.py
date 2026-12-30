"""Build zvc_fl4.ko (4-pipeline unified FL kernel module)."""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool
CC = arm_tool("gcc")
AS = arm_tool("as")
LD = arm_tool("ld")
NM = arm_tool("nm")
RE = arm_tool("readelf")
OD = arm_tool("objdump")
OUT = HERE / "build"

CFLAGS = ["-march=armv5te", "-marm", "-Os", "-ffreestanding", "-fno-builtin",
          "-fno-pic", "-fno-stack-protector", "-fstack-usage"]
# ZV-E10 runs Linux 3.0.27_nl-rt106+ SMP preempt ARMv7 (meta_fl4.S vermagic).
# Keep module_fl4.c / stub_fl4.c on their existing ARMv5TE instruction contract,
# and compile de24_engine.c with ARMv7-A so 32-bit C11 atomics emit inline
# ldrex/strex/dmb without any unresolved __atomic_* / __sync_* libgcc imports.
DE24_CFLAGS = ["-march=armv7-a", "-mfloat-abi=soft", *CFLAGS[1:]]
ALLOWED_KMOD_UNDEF = {
    "__aeabi_uidiv",
    "kallsyms_lookup_name",
    "memcpy",
    "on_each_cpu",
    "printk",
    "stop_machine",
}

DIAG_VARIANTS = {
    "baseline": [],
    "photo_thin": ["-DZVC_DIAG_PHOTO_THIN=1"],
    "preview_thin": ["-DZVC_DIAG_PREVIEW_THIN=1"],
    "both_thin": ["-DZVC_DIAG_PHOTO_THIN=1", "-DZVC_DIAG_PREVIEW_THIN=1"],
    "photo_tailcall": [
        "-DZVC_DIAG_PHOTO_TAILCALL=1",
        "-DZVC_DIAG_PREVIEW_THIN=1",
    ],
}


def run(cmd):
    return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True)


def parse_su(su_path):
    entries = {}
    if not su_path.exists():
        return entries
    for line in su_path.read_text(encoding="utf-8").splitlines():
        parts = line.split("\t")
        if len(parts) >= 3:
            func = parts[0].split(":")[-1]
            entries[func] = {"bytes": int(parts[1]), "kind": parts[2].strip()}
    return entries


def build_ko(out_dir, ko_name, extra_cflags):
    out_dir.mkdir(parents=True, exist_ok=True)
    objs = []
    stack_usage = {}
    for src in ["module_fl4.c", "stub_fl4.c", "de24_engine.c"]:
        stem = Path(src).stem
        o = out_dir / f"{stem}.o"
        src_cflags = DE24_CFLAGS if src == "de24_engine.c" else CFLAGS
        run([CC, *src_cflags, *extra_cflags, "-c", HERE / src, "-o", o])
        objs.append(o)
        stack_usage[src] = parse_su(out_dir / f"{stem}.su")
    mo = out_dir / "meta_fl4.o"
    run([AS, "-march=armv5te", "-o", mo, HERE / "meta_fl4.S"])
    objs.append(mo)
    ko = out_dir / ko_name
    run([LD, "-r", "-o", ko, *objs])

    data = ko.read_bytes()
    rels = run([RE, "-rW", ko]).stdout
    types = sorted({line.split()[2] for line in rels.splitlines()
                    if len(line.split()) >= 3 and line.strip()[:1].isdigit()})
    allowed = {"R_ARM_ABS32", "R_ARM_CALL", "R_ARM_JUMP24"}
    bad = [t for t in types if t not in allowed]
    if bad:
        raise SystemExit(f"UNSUPPORTED KERNEL RELOC TYPES in {ko}: {bad}")
    syms = run([NM, ko]).stdout
    undef_syms = sorted({
        line.split()[-1]
        for line in run([NM, "-u", ko]).stdout.splitlines()
        if line.strip()
    })
    bad_undef = [s for s in undef_syms if s not in ALLOWED_KMOD_UNDEF]
    if bad_undef:
        raise SystemExit(
            f"UNSUPPORTED UNDEFINED KERNEL SYMBOLS in {ko}: {bad_undef} "
            f"(allowed: {sorted(ALLOWED_KMOD_UNDEF)})"
        )
    disasm = run([OD, "-d", ko]).stdout
    (out_dir / f"{ko.stem}.disasm.txt").write_text(disasm, encoding="utf-8")
    return {
        "file": ko.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "reloc_types": types,
        "extra_cflags": extra_cflags,
        "has_init": " T init_module" in syms,
        "has_cleanup": " T cleanup_module" in syms,
        "has_this_module": " D __this_module" in syms,
        "stack_usage": stack_usage,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--diag-variants", action="store_true",
                        help="Build all Phase-1 HDR Gamma diagnostic variants")
    parser.add_argument("--fl24-test", action="store_true",
                        help="Build the isolated FL24 test module")
    parser.add_argument("--dynamic-chroma", action="store_true",
                        help="Build the normal 24-coefficient module (the default)")
    parser.add_argument("--de24-log", action="store_true",
                        help="Opt-in: enable zvc_de24 kernel debug printk logs (disabled in release builds)")
    args = parser.parse_args()
    if sum((args.diag_variants, args.fl24_test, args.dynamic_chroma)) > 1:
        parser.error("choose one diagnostic build")

    OUT.mkdir(exist_ok=True)
    if args.fl24_test:
        vdir = OUT / "diag" / "fl24-latched"
        info = build_ko(vdir, "zvc_fl4_fl24test.ko", ["-DZVC_ENABLE_FL24_TEST=1"])
        (vdir / "manifest.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(info, indent=2))
        return
    if args.diag_variants:
        diag_root = OUT / "diag"
        manifest = {"toolchain": run([CC, "--version"]).stdout.splitlines()[0], "variants": {}}
        for name, flags in DIAG_VARIANTS.items():
            vdir = diag_root / name
            manifest["variants"][name] = build_ko(vdir, f"zvc_fl4_{name}.ko", flags)
        (diag_root / "diag-manifest.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(manifest, indent=2))
        return

    flags = ["-DZVC_ENABLE_DYNAMIC_CHROMA=1"]
    if args.de24_log:
        flags.append("-DZVC_DE24_LOG=1")
    info = build_ko(OUT, "zvc_fl4.ko", flags)
    loader = OUT / "load_looks.elf"
    run([CC, *CFLAGS, "-nostdlib", "-static", "-Wl,--build-id=none", "-Wl,-e,_start",
         HERE / "load_looks.c", "-o", loader])
    info["hooks"] = {
        "coord": "0x63de8740",
        "chroma_reader": "0x63b0085e",
        "grid_adapter": "0x63dec4a8",
        "ec_gamma": "0x63be0182",
        "ec_gamma_return": "0x63be0598",
        "movie_isp_gamma": "0x63e1a9b2",
        "movie_buffer_gamma": "0x63e1aac0",
        "style_copy": "0x635d1990",
    }
    info["fds"] = {"sel": "0x7e57", "mask": "0x7e58", "stat": "0x7e59",
                   "adjust": "0x7e5a", "tone": "0x7e5b", "load": "0x7e5c",
                   "apply": "0x7e5d", "catalog": "0x7e5e"}
    (OUT / "kmod-manifest.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
