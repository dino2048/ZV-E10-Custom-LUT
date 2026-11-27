"""Build zvc_fl4.ko (4-pipeline unified FL kernel module)."""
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
OUT = HERE / "build"

CFLAGS = ["-march=armv5te", "-marm", "-Os", "-ffreestanding", "-fno-builtin",
          "-fno-pic", "-fno-stack-protector"]


def run(cmd):
    return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True)


def main():
    OUT.mkdir(exist_ok=True)
    objs = []
    for src in ["module_fl4.c", "stub_fl4.c"]:
        o = OUT / (Path(src).stem + ".o")
        run([CC, *CFLAGS, "-c", HERE / src, "-o", o])
        objs.append(o)
    mo = OUT / "meta_fl4.o"
    run([AS, "-march=armv5te", "-o", mo, HERE / "meta_fl4.S"])
    objs.append(mo)
    ko = OUT / "zvc_fl4.ko"
    run([LD, "-r", "-o", ko, *objs])

    loader = OUT / "load_looks.elf"
    run([CC, *CFLAGS, "-nostdlib", "-static", "-Wl,--build-id=none", "-Wl,-e,_start",
         HERE / "load_looks.c", "-o", loader])
    data = ko.read_bytes()
    rels = run([RE, "-rW", ko]).stdout
    types = sorted({line.split()[2] for line in rels.splitlines()
                    if len(line.split()) >= 3 and line.strip()[:1].isdigit()})
    allowed = {"R_ARM_ABS32", "R_ARM_CALL", "R_ARM_JUMP24"}
    bad = [t for t in types if t not in allowed]
    if bad:
        raise SystemExit(f"UNSUPPORTED KERNEL RELOC TYPES: {bad}")
    syms = run([NM, ko]).stdout
    info = {
        "file": ko.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "reloc_types": types,
        "has_init": " T init_module" in syms,
        "has_cleanup": " T cleanup_module" in syms,
        "has_this_module": " D __this_module" in syms,
        "hooks": {
            "coord": "0x63de876e",
            "grid_adapter": "0x63dec4a8",
            "photo_gamma_site": "0x63e28338",
            "photo_gamma_cave": "0x63b86e68",
            "preview_gamma": "0x63e1a9b2",
        },
        "fds": {"sel": "0x7e57", "mask": "0x7e58", "stat": "0x7e59",
                "adjust": "0x7e5a", "tone": "0x7e5b", "load": "0x7e5c",
                "apply": "0x7e5d", "catalog": "0x7e5e"},
    }
    (OUT / "kmod-manifest.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
