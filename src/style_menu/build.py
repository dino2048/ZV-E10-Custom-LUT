"""Build the style-menu injection blob and emit the installer manifest.

The blob is linked at 0 and copied at install time to the libObj.so RX cave
(file 0x11964ee). Every R_ARM_ABS32/R_ARM_RELATIVE word is listed so the guard
can add the cave base; the two hook resume words point into viewUnified2 and
are patched with the live base by the guard.
"""
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool
CC = arm_tool("gcc")
AS = arm_tool("as")
LD = arm_tool("ld")
OC = arm_tool("objcopy")
NM = arm_tool("nm")
RE = arm_tool("readelf")

DRYRUN = "--dryrun" in sys.argv
NOPAYLOAD = "--nopayload" in sys.argv

# Behaviour variants: each defines exactly one of the display patches.
VARIANTS = {
    "base": [],
    "C": ["-DPATCH_C"],
    "A": ["-DPATCH_A"],
    "B": ["-DPATCH_B"],
    "D": ["-DPATCH_C", "-DPATCH_D"],
    "DA": ["-DPATCH_C", "-DPATCH_D", "-DPATCH_A", "-DZVC_CATALOG_UI"],
    "CAB": ["-DPATCH_C", "-DPATCH_A", "-DPATCH_B"],
}
VARIANT = "base"
for _i, _a in enumerate(sys.argv):
    if _a.startswith("--variant="):
        VARIANT = _a.split("=", 1)[1]
    elif _a == "--variant" and _i + 1 < len(sys.argv):
        VARIANT = sys.argv[_i + 1]
if VARIANT not in VARIANTS:
    raise SystemExit("unknown variant %r (choose %s)" % (VARIANT, ", ".join(VARIANTS)))

if NOPAYLOAD:
    OUT = HERE / "build_np"
elif DRYRUN:
    OUT = HERE / "build_dry"
else:
    OUT = HERE / ("build" if VARIANT == "base" else "build_" + VARIANT)

# ZV-E10 2.02/2.03 anchors (file offsets == VMAs)
HOOK_SET_ROOT = 0x861EE8        # after push; 16 original bytes end at 0x861ef8
RESUME_SET_ROOT = 0x861EF8      # normal resume (Thumb bit added by guard)
RESUME_SET_ROOT_ZERO = 0x861F04 # r1 == 0 branch target
HOOK_ENTER = 0x86292C           # PAS_MenuListTab::openLevel2Popup entry
RESUME_ENTER = 0x862934         # after the original 8 bytes
CAVE_OFFSET = 0xA6EA30          # viewUnified2.so zero run in .text (file offset)
CAVE_SIZE = 12000
IMG_CAVE_OFF = 0x1000           # image hook lives in the unused tail of the cave
IMG_SITE_OFF = 0x85EDDE         # libObj.so record-lookup tail (12 bytes)
LINK_BASE = 0x10000000


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True,
                          capture_output=True, text=True, **kw)


def main():
    OUT.mkdir(exist_ok=True)
    obj_c = OUT / "payload.o"
    obj_h = OUT / "hooks.o"
    elf = OUT / "style_menu.elf"
    blob = OUT / "style_menu.bin"
    script = OUT / "link.ld"

    run([CC, "-mthumb", "-march=armv5te", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-pic", "-fno-stack-protector", "-fno-exceptions",
         *VARIANTS[VARIANT],
         *(["-DDRYRUN=1"] if DRYRUN else []), "-c",
         HERE / "payload.c", "-o", obj_c])
    run([AS, "-march=armv7-a", *(["--defsym", "NOPAYLOAD=1"] if NOPAYLOAD else []),
         *(["--defsym", "FULLSCREEN_PACK_MENU=1"] if VARIANT == "DA" else []),
         "-o", obj_h, HERE / "hooks.S"])

    hooks, cold, context = (0x880, 0x8F0, 0x980) if VARIANT == "DA" else (0x800, 0x870, 0x900)
    script.write_text(
        "SECTIONS {\n"
        "  . = 0x10000000;\n"
        "  .text : { *(.text*) }\n"
        f"  . = {LINK_BASE + hooks:#x};\n"
        "  .hooks : { *(.hooks) }\n"
        f"  . = {LINK_BASE + cold:#x};\n"
        "  .cold : { *(.cold) }\n"
        f"  . = {LINK_BASE + context:#x};\n"
        "  .ctx : { *(.ctx) }\n"
        "  . = ALIGN(4);\n"
        "  .data : { *(.data*) *(.rodata*) }\n"
        "  .menu_hooks : { *(.zvc_menu_hooks) }\n"
        "  /DISCARD/ : { *(.ARM.attributes) *(.comment) }\n"
        "}\n", encoding="ascii")
    run([LD, "--emit-relocs", "-T", script, "-e", "hook_set_root", "-o", elf, obj_c, obj_h])
    run([OC, "-O", "binary", elf, blob])

    data = blob.read_bytes()
    if len(data) > CAVE_SIZE:
        raise SystemExit(f"blob {len(data)} exceeds cave {CAVE_SIZE}")

    if VARIANT == "DA" and len(data) > IMG_CAVE_OFF:
        raise SystemExit("DA blob overlaps the image hook region")

    # Relocations to apply at install time (addend lives in the word).
    relocs = []
    text = run([RE, "-rW", elf]).stdout
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]{8})\s+[0-9a-f]+\s+(R_ARM_ABS32|R_ARM_RELATIVE)\b", line.strip())
        if m:
            off = int(m.group(1), 16)
            if off + 4 <= len(data):
                relocs.append({"offset": off, "type": m.group(2)})

    syms = {}
    nm = run([NM, elf]).stdout
    for line in nm.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)

    needed = ["payload_before_set_root", "payload_before_enter", "payload_ctx",
              "hook_set_root", "hook_enter", "hook_set_root_resume1",
              "hook_set_root_resume2", "hook_enter_resume",
              "hook_fn_set_root", "hook_fn_enter"]
    missing = [n for n in needed if n not in syms]
    if missing:
        raise SystemExit("missing symbols: " + ", ".join(missing))

    manifest = {
        "mode": "nopayload" if NOPAYLOAD else ("dryrun" if DRYRUN else "install"),
        "variant": VARIANT,
        "defines": VARIANTS[VARIANT],
        "blob": blob.name,
        "blob_size": len(data),
        "blob_sha256": hashlib.sha256(data).hexdigest(),
        "cave": {"libobj_offset": hex(CAVE_OFFSET), "size": CAVE_SIZE},
        "hooks": {
            "set_root": {"site": hex(HOOK_SET_ROOT), "size": 16,
                         "resume": hex(RESUME_SET_ROOT),
                         "resume_zero": hex(RESUME_SET_ROOT_ZERO),
                         "trampoline": hex(syms["hook_set_root"]),
                         "resume_word1": syms["hook_set_root_resume1"],
                         "resume_word2": syms["hook_set_root_resume2"]},
            "enter": {"site": hex(HOOK_ENTER), "size": 8,
                      "resume": hex(RESUME_ENTER),
                      "trampoline": hex(syms["hook_enter"]),
                      "resume_word": syms["hook_enter_resume"]},
        },
        "ctx_offset": syms["payload_ctx"],
        "link_base": hex(LINK_BASE),
        "relocations": relocs,
        "symbols": {n: syms[n] for n in needed},
    }
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n",
                                        encoding="utf-8")

    # ---- image-resource hook: second blob, copied to CAVE_OFF + 0x1000 ----
    img_c = OUT / "img_hook.o"
    img_s = OUT / "img_hook_s.o"
    img_elf = OUT / "img_hook.elf"
    img_bin = OUT / "img_hook.bin"
    img_ld = OUT / "img_link.ld"
    run([CC, "-mthumb", "-march=armv5te", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-pic", "-fno-stack-protector", "-fno-exceptions", "-c",
         HERE / "img_hook.c", "-o", img_c])
    run([AS, "-march=armv7-a", "-o", img_s, HERE / "img_hook.S"])
    img_ld.write_text(
        "SECTIONS {\n"
        "  . = 0;\n"
        "  .text : { *(.text*) }\n"
        "  . = ALIGN(4);\n"
        "  .data : { *(.data*) *(.rodata*) }\n"
        "  /DISCARD/ : { *(.ARM.attributes) *(.comment) }\n"
        "}\n", encoding="ascii")
    run([LD, "-T", img_ld, "-e", "img_entry", "-o", img_elf, img_c, img_s])
    run([OC, "-O", "binary", img_elf, img_bin])
    img = img_bin.read_bytes()
    if IMG_CAVE_OFF + len(img) > CAVE_SIZE:
        raise SystemExit(f"img blob {len(img)} does not fit after {IMG_CAVE_OFF:#x}")
    isyms = {}
    for line in run([NM, img_elf]).stdout.splitlines():
        p = line.split()
        if len(p) == 3:
            isyms[p[2]] = int(p[0], 16)
    ineed = ["img_entry", "img_hook", "d_img_fn", "d_bind", "d_ctor", "d_ret", "d_state", "img_state"]
    imissing = [n for n in ineed if n not in isyms]
    if imissing:
        raise SystemExit("missing img symbols: " + ", ".join(imissing))
    manifest["img"] = {
        "size": len(img),
        "sha256": hashlib.sha256(img).hexdigest(),
        "cave_offset": hex(IMG_CAVE_OFF),
        "site": hex(IMG_SITE_OFF),
        "symbols": {n: isyms[n] for n in ineed},
    }
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n",
                                        encoding="utf-8")

    iinc = OUT / "img.inc"
    ilines = ["static const unsigned char img_blob[] = {"]
    for i in range(0, len(img), 12):
        ilines.append("  " + ",".join(str(b) for b in img[i:i + 12]) + ",")
    ilines.append("};")
    ilines.append(f"static const unsigned int img_len = {len(img)}u;")
    iinc.write_text("\n".join(ilines) + "\n", encoding="ascii")

    # ---- guard build: blob embedded as a C array ----
    inc = OUT / "blob.inc"
    lines = ["static const unsigned char blob[] = {"]
    for i in range(0, len(data), 12):
        lines.append("  " + ",".join(str(b) for b in data[i:i + 12]) + ",")
    lines.append("};")
    lines.append(f"static const unsigned int blob_len = {len(data)}u;")
    inc.write_text("\n".join(lines) + "\n", encoding="ascii")
    guard_c = HERE / "guard.c"
    guard_o = OUT / "guard_main.o"
    start_o = OUT / "start.o"
    guard = OUT / "style_menu_guard.elf"
    # Guard macros are offsets INSIDE the blob (relative to LINK_BASE), never
    # absolute link addresses: guard.c adds cave/search-base to them.
    off = {n: syms[n] - LINK_BASE for n in
           ("hook_set_root", "hook_enter", "hook_set_root_resume1",
            "hook_set_root_resume2", "hook_enter_resume")}
    for n, v in off.items():
        if not (0 <= v < len(data)):
            raise SystemExit(f"{n} offset {v:#x} outside blob")
    run([CC, "-mthumb", "-march=armv7-a", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-stack-protector", "-I", OUT,
         f"-DTRAMP_SET={off['hook_set_root']}u",
         f"-DTRAMP_ENTER={off['hook_enter']}u",
         f"-DRESUME1_OFF={off['hook_set_root_resume1']}u",
         f"-DRESUME2_OFF={off['hook_set_root_resume2']}u",
         f"-DRESUME_ENT_OFF={off['hook_enter_resume']}u",
         f"-DFN_SET_OFF={syms['hook_fn_set_root'] - LINK_BASE}u",
         f"-DFN_ENTER_OFF={syms['hook_fn_enter'] - LINK_BASE}u",
         f"-DPAYLOAD_SET_OFF={syms['payload_before_set_root'] - LINK_BASE}u",
         f"-DPAYLOAD_ENTER_OFF={syms['payload_before_enter'] - LINK_BASE}u",
         f"-DIMG_CAVE_OFF={IMG_CAVE_OFF}u",
         f"-DIMG_SITE_OFF={IMG_SITE_OFF}u",
         f"-DIMG_ENTRY_OFF={isyms['img_entry']}u",
         f"-DIMG_FN_OFF={isyms['img_hook']}u",
         f"-DIMG_D_FN_OFF={isyms['d_img_fn']}u",
         f"-DIMG_D_BIND_OFF={isyms['d_bind']}u",
         f"-DIMG_D_CTOR_OFF={isyms['d_ctor']}u",
         f"-DIMG_D_RET_OFF={isyms['d_ret']}u",
         f"-DIMG_D_STATE_OFF={isyms['d_state']}u",
         f"-DIMG_STATE_OFF={isyms['img_state']}u",
         "-c", guard_c, "-o", guard_o])
    run([AS, "-march=armv7-a", "-o", start_o, HERE / "start.S"])
    run([LD, "-Ttext=0x10000", "-e", "_start", "-o", guard, start_o, guard_o])
    gd = guard.read_bytes()
    manifest["guard"] = {"file": guard.name, "bytes": len(gd),
                         "sha256": hashlib.sha256(gd).hexdigest()}
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n",
                                        encoding="utf-8")

    print(json.dumps({"bytes": len(data), "sha256": manifest["blob_sha256"],
                      "relocs": len(relocs), "ctx": hex(syms["payload_ctx"]),
                      "tramp_set": hex(syms["hook_set_root"]),
                      "tramp_enter": hex(syms["hook_enter"])}, indent=1))


if __name__ == "__main__":
    main()
