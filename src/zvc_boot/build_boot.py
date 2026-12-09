"""Build freestanding zvc_boot.elf + libzvc_preload.so for direct eMMC boot persistence on ZV-E10 2.02/2.03."""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from arm_toolchain import arm_tool
BASE = HERE.parent
OUT = HERE / "build"
INSTALL_DIR = OUT / "manual-install"
COMPANION_NAMES = ("zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
INSTALL_NAMES = (*COMPANION_NAMES, "zve10_looks.bin", "zvc_boot.elf", "libzvc_preload.so")


def run(cmd):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if r.returncode != 0:
        print("STDOUT:", r.stdout)
        print("STDERR:", r.stderr)
        raise SystemExit(f"Command failed: {cmd}")
    return r.stdout


def nm_syms(elf: Path):
    out = run([arm_tool("nm"), elf])
    syms = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    return syms


def artifact_constants(prefix, data):
    return (f"#define {prefix}_SIZE {len(data)}u\n"
            f"#define {prefix}_CRC 0x{zlib.crc32(data):08x}u\n")


def relocation_table(prefix, elf, data, base):
    offsets = []
    for line in run([arm_tool("readelf"), "-rW", elf]).splitlines():
        fields = line.split()
        if len(fields) < 3 or fields[2] != "R_ARM_ABS32":
            continue
        offset = int(fields[0], 16) - base
        if not 0 <= offset <= len(data) - 4:
            raise ValueError(f"{elf}: relocation outside binary: {line}")
        target = int.from_bytes(data[offset:offset + 4], "little")
        if not base <= target < base + len(data):
            raise ValueError(f"{elf}: relocation target outside binary: {line}")
        offsets.append(offset)
    if not offsets or len(offsets) != len(set(offsets)):
        raise ValueError(f"{elf}: missing or duplicate relocations")
    offsets = ", ".join(hex(o) for o in sorted(offsets))
    return f"static const uint16_t {prefix}_relocations[] = {{ {offsets} }};\n"


def install_generation(files):
    return hashlib.sha256(b"".join(files[name] for name in COMPANION_NAMES)).hexdigest()[:24]


def install_manifest(files):
    return {
        "generation": install_generation(files),
        "files": {
            name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in files.items()
        },
    }


def read_install_set():
    files = {name: (INSTALL_DIR / name).read_bytes() for name in INSTALL_NAMES}
    if json.loads((INSTALL_DIR / "manifest.json").read_text(encoding="utf-8")) != install_manifest(files):
        raise SystemExit("manual-install files do not match; rerun build_boot.py")
    return files


def write_install_set(files):
    INSTALL_DIR.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as temporary:
        stage = Path(temporary)
        for name in INSTALL_NAMES:
            (stage / name).write_bytes(files[name])
        (stage / "manifest.json").write_text(
            json.dumps(install_manifest(files), indent=2) + "\n", encoding="utf-8")
        for name in (*INSTALL_NAMES, "manifest.json"):
            (stage / name).replace(INSTALL_DIR / name)



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, required=True, help="24-coefficient v2 filter bundle")
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True)
    da_dir = BASE / "style_menu" / "build_DA"
    lv_dir = BASE / "lut_view" / "build"
    da_bin, lv_bin = da_dir / "style_menu.bin", lv_dir / "lut_view.bin"
    da_elf = da_dir / "style_menu.elf"
    da_syms = nm_syms(da_elf)
    da_link = 0x10000000
    lv_m = json.loads((BASE / "lut_view" / "build" / "manifest.json").read_text())
    lv_syms = {k: int(v, 16) for k, v in lv_m["symbols"].items()}
    lv_link = int(lv_m["link_base"], 16)


    da_m = json.loads((da_dir / "manifest.json").read_text(encoding="utf-8"))
    module_dir = BASE / "fl4_kmod/build"
    module = (module_dir / "zvc_fl4.ko").read_bytes()
    bundle = args.bundle.read_bytes()
    if len(bundle) < 24 or bundle[:8] != b"ZVLOOK01":
        parser.error("invalid filter bundle header")
    version, count, stride = struct.unpack_from("<III", bundle, 8)
    if ((version, stride) != (2, 2204) or not 1 <= count <= 18 or
            len(bundle) != 24 + count * stride or
            zlib.crc32(bundle[:-4]) != struct.unpack_from("<I", bundle, len(bundle) - 4)[0]):
        parser.error("a valid 24-coefficient v2 bundle is required")
    if any(struct.unpack_from("<I", bundle, 20 + slot * stride + 100)[0] not in (2, 3)
           for slot in range(count)):
        parser.error("all filters must include 24 coefficients; mixed bundles are unsupported")
    if version == 2:
        manifest = json.loads((module_dir / "kmod-manifest.json").read_text(encoding="utf-8"))
        if ("-DZVC_ENABLE_DYNAMIC_CHROMA=1" not in manifest["extra_cflags"] or
                hashlib.sha256(module).hexdigest() != manifest["sha256"]):
            parser.error("version 2 bundles require a matching --dynamic-chroma module build")
    files = {
        "zvc_fl4.ko": module,
        "style_menu.bin": da_bin.read_bytes(),
        "lut_view.bin": lv_bin.read_bytes(),
        "zve10_looks.bin": bundle,
    }
    da_data, lv_data = files["style_menu.bin"], files["lut_view.bin"]
    if not 0 < len(lv_data) <= 6880 or not 0 < len(da_data) <= 0x1000:
        raise SystemExit("UI blobs exceed their native cave regions")
    if (da_m.get("variant") != "DA" or "-DZVC_CATALOG_UI" not in da_m.get("defines", [])
            or hashlib.sha256(da_data).hexdigest() != da_m.get("blob_sha256")):
        raise SystemExit("Invalid catalog DA menu; run style_menu/build.py --variant DA")
    if hashlib.sha256(lv_data).hexdigest() != lv_m["sha256"]:
        raise SystemExit("LUT view manifest does not match the binary")
    # 2) Build freestanding ARM shared library libzvc_preload.so (DT_INIT = zvc_preload_init)
    preload_so = OUT / "libzvc_preload.so"
    run([arm_tool("gcc"), "-march=armv7-a", "-marm", "-mfpu=vfpv3", "-mfloat-abi=softfp",
         "-fPIC", "-fvisibility=hidden", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-stack-protector", "-nostdlib", "-shared", "-Wl,-z,text",
         "-Wl,-init,zvc_preload_init", "-Wl,-soname,libzvc_preload.so",
         "-Wl,--build-id=none", HERE / "libzvc_preload.c", HERE / "sd_update.c", HERE / "pack_store.c",
         BASE / "lut_view/lut_view.c", "-o", preload_so])

    # Verify dynamic header of libzvc_preload.so has INIT and ZERO NEEDED libs!
    dyn = run([arm_tool("readelf"), "-d", preload_so])
    print("=== libzvc_preload.so DYNAMIC ===")
    print(dyn)
    assert "(INIT)" in dyn, "Missing DT_INIT!"
    assert "(NEEDED)" not in dyn, "Unexpected external library dependency!"
    assert not run([arm_tool("nm"), "-u", preload_so]).strip(), "Unresolved preload symbol"


    preload_data = preload_so.read_bytes()
    preload_syms = nm_syms(preload_so)

    cfg = f"""#pragma once
#include <stdint.h>
#define DA_LINK          {da_link:#x}u
#define DA_OFF_SET_RES1  {da_syms['hook_set_root_resume1'] - da_link:#x}u
#define DA_OFF_SET_RES2  {da_syms['hook_set_root_resume2'] - da_link:#x}u
#define DA_OFF_ENT_RES   {da_syms['hook_enter_resume'] - da_link:#x}u
#define DA_OFF_FN_SET    {da_syms['hook_fn_set_root'] - da_link:#x}u
#define DA_OFF_FN_ENT    {da_syms['hook_fn_enter'] - da_link:#x}u
#define DA_OFF_FN_LBL    {da_syms['hook_fn_label_set_text'] - da_link:#x}u
#define DA_OFF_PAY_SET   {da_syms['payload_before_set_root'] - da_link:#x}u
#define DA_OFF_PAY_ENT   {da_syms['payload_before_enter'] - da_link:#x}u
#define DA_OFF_HOOK_SET  {da_syms['hook_set_root'] - da_link:#x}u
#define DA_OFF_HOOK_ENT  {da_syms['hook_enter'] - da_link:#x}u
#define DA_OFF_CTX       {da_syms['payload_ctx'] - da_link:#x}u

#define LV_OFF_FN_ACT    {lv_syms['lv_fn_on_action'] - lv_link:#x}u
#define LV_OFF_FN_EXT    {lv_syms['lv_fn_on_exit'] - lv_link:#x}u
#define LV_OFF_FN_CUR    {lv_syms['lv_fn_on_cursor'] - lv_link:#x}u
#define LV_OFF_FN_CS_KEY {lv_syms['lv_fn_cs_custom_key'] - lv_link:#x}u
#define LV_OFF_FN_VALUE  {lv_syms['lv_fn_settings_value'] - lv_link:#x}u
#define LV_OFF_RES_ACT   {lv_syms['lv_resume_action'] - lv_link:#x}u
#define LV_OFF_RES_EXT   {lv_syms['lv_resume_exit'] - lv_link:#x}u
#define LV_OFF_RES_CUR   {lv_syms['lv_resume_cursor'] - lv_link:#x}u
#define LV_OFF_RES_VALUE {lv_syms['lv_resume_value'] - lv_link:#x}u
#define LV_OFF_TRAMP_ACT {lv_syms['lv_tramp_action'] - lv_link:#x}u
#define LV_OFF_TRAMP_EXT {lv_syms['lv_tramp_exit'] - lv_link:#x}u
#define LV_OFF_TRAMP_CS_KEY {lv_syms['lv_tramp_cs_custom_key'] - lv_link:#x}u
#define LV_OFF_TRAMP_CUR {lv_syms['lv_tramp_cursor'] - lv_link:#x}u
#define LV_OFF_FN_OPEN_VB_IN {lv_syms['lv_fn_open_vb_inner'] - lv_link:#x}u
#define LV_OFF_RES_OPEN_VB   {lv_syms['lv_resume_open_vb'] - lv_link:#x}u
"""
    cfg += f"#define LV_OFF_VALUE {lv_syms['lv_tramp_settings_value'] - lv_link:#x}u\n"
    cfg += f"#define DA_SD_ENABLED {da_syms['da_sd_enabled']:#x}u\n"
    cfg += f"#define DA_SD_ROW {da_syms['da_sd_row']:#x}u\n"
    cfg += f"#define DA_MANAGE_ROW {da_syms['da_manage_row']:#x}u\n"
    cfg += f"#define DA_SHORTCUT_INIT {da_syms['da_shortcut_init']:#x}u\n"
    cfg += f"#define DA_SHORTCUT_ROW {da_syms['da_shortcut_row']:#x}u\n"
    for name in ("popup_draw", "popup_renderer", "popup_confirm", "popup_confirmer"):
        cfg += f"#define DA_OFF_{name.upper()} {da_syms['da_' + name] - da_link:#x}u\n"
    for name in ("menu_action", "menu_ok", "menu_exit", "menu_redraw"):
        for symbol in (name, name + "_handler", name + "_resume"):
            cfg += f"#define DA_OFF_{symbol.upper()} {da_syms['da_' + symbol] - da_link:#x}u\n"
    cfg += f"#define DA_OFF_NATIVE_MENU_REDRAW {da_syms['da_native_menu_redraw'] - da_link:#x}u\n"
    cfg += artifact_constants("SD_SO", preload_data)
    # The first file-backed segment maps at offset zero. Verify its executable
    # bytes in im.elf as well, since the on-disk file can have been replaced.
    h = struct.unpack_from("<16sHHIIIIIHHHHHH", preload_data)
    segments = [struct.unpack_from("<8I", preload_data, h[5] + i * h[9]) for i in range(h[10])]
    text = next(ph for ph in segments if ph[0] == 1 and ph[6] & 1)
    data = next(ph for ph in segments if ph[0] == 1 and ph[6] & 2)
    if text[1] or text[2] or text[6] & 2 or data[6] & 1 or not 0 < text[4] <= 49152:
        raise SystemExit("Unexpected preload executable segment layout")
    for prefix, names in (("SD", ("enter", "draw", "confirm", "lang_text", "shortcut_init",
                                  "set_root", "menu_action", "menu_ok", "menu_exit", "menu_redraw")),
                          ("LV", ("before_enter", "on_action", "on_exit", "on_cursor", "settings_value", "on_cs_custom_key"))):
        for name in names:
            offset = preload_syms[("zvc_sd_" if prefix == "SD" else "lv_") + name]
            if offset % 4 or not 0 < offset <= text[4] - 4:
                raise SystemExit(f"Preload entry {name} outside ARM executable code")
            cfg += f"#define {prefix}_SO_{name.upper()} {offset:#x}u\n"
    cfg += f"#define UI_SO_BINDING {preload_syms['zvc_ui_binding']:#x}u\n"
    cfg += f"#define UI_SO_STATE {preload_syms['g_lv']:#x}u\n"
    cfg += f"#define UI_SO_RW_START {data[2]:#x}u\n"
    cfg += f"#define UI_SO_RW_FILE_END {data[2] + data[4]:#x}u\n"
    cfg += f"#define UI_SO_RW_END {data[2] + data[5]:#x}u\n"
    cfg += artifact_constants("SD_TEXT", preload_data[:text[4]])

    release = install_generation(files)
    cfg += f'#define ZVC_RELEASE_DIR "/setting/zvc/releases/{release}/"\n'
    cfg += artifact_constants("DA", da_data)
    cfg += artifact_constants("LV", lv_data)
    cfg += artifact_constants("KMOD", files["zvc_fl4.ko"])
    cfg += relocation_table("da", da_elf, da_data, da_link)
    (OUT / "boot_cfg.h").write_text(cfg, encoding="utf-8")

    # 1) Build freestanding static ARM zvc_boot.elf
    boot_elf = OUT / "zvc_boot.elf"
    run([arm_tool("gcc"), "-march=armv7-a", "-marm", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-stack-protector", "-nostdlib", "-static", "-Wl,-e,_start",
         "-Wl,--build-id=none", "-DZVC_BOOT_STORAGE", "-I", HERE, HERE / "zvc_boot.c",
         HERE / "pack_store.c", "-o", boot_elf])

    files["zvc_boot.elf"] = boot_elf.read_bytes()
    files["libzvc_preload.so"] = preload_data
    write_install_set(files)
    (OUT / "release.json").write_text(json.dumps({"generation": release}, indent=2) + "\n", encoding="ascii")
    print(f"Manual install: copy the six payload files from {INSTALL_DIR} to /setting/zvc/")

    for f in (boot_elf, preload_so):
        b = f.read_bytes()
        print(f"{f.name}: {len(b)} bytes, md5={hashlib.md5(b).hexdigest()}")


if __name__ == "__main__":
    main()
