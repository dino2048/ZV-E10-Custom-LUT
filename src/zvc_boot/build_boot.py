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
from arm_toolchain import arm_tool, reproducible_env
from lut_view.build_lcd_ui import LCD_UI_NAME, build_lcd_ui
from lcd_icons.build_icons import COMPARE_NAME, ICONS_NAME, PREVIEW_NAME, build as build_icons
BASE = HERE.parent
REPO_ROOT = BASE.parent
OUT = HERE / "build"
INSTALL_DIR = OUT / "manual-install"
COMPANION_NAMES = ("zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
INSTALL_NAMES = (*COMPANION_NAMES, "zve10_looks.bin", "zvc_boot.elf", "libzvc_preload.so")


def run(cmd, cwd=None):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=reproducible_env(),
                       capture_output=True, text=True)
    if r.returncode != 0:
        print("STDOUT:", r.stdout)
        print("STDERR:", r.stderr)
        raise SystemExit(f"Command failed: {cmd}")
    if "warning:" in r.stderr.lower():
        raise SystemExit(r.stderr)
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


def install_manifest(files, target_firmware=None):
    mf = {
        "generation": install_generation(files),
        "files": {
            name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in files.items()
        },
    }
    if target_firmware is not None:
        mf["target_firmware"] = target_firmware
    return mf


def read_install_set():
    files = {name: (INSTALL_DIR / name).read_bytes() for name in INSTALL_NAMES}
    if json.loads((INSTALL_DIR / "manifest.json").read_text(encoding="utf-8")) != install_manifest(files):
        raise SystemExit("manual-install files do not match; rerun build_boot.py")
    return files


def write_install_set(files, directory, target_firmware=None):
    directory.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory.parent) as temporary:
        stage = Path(temporary)
        for name in files:
            (stage / name).write_bytes(files[name])
        (stage / "manifest.json").write_text(
            json.dumps(install_manifest(files, target_firmware=target_firmware), indent=2) + "\n",
            encoding="utf-8", newline="\n")
        for name in (*files, "manifest.json"):
            (stage / name).replace(directory / name)



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, required=True, help="24-coefficient v2 filter bundle")
    parser.add_argument("--reuse-prebuilt-module", action="store_true",
                        help="use the verified release kernel module for a user-space-only build")
    lcd_modes = parser.add_mutually_exclusive_group()
    lcd_modes.add_argument("--lcd-readonly", action="store_true",
                           help="build a separate kit that probes LCD state without applying calibration")
    lcd_modes.add_argument("--lcd-write-trace", action="store_true",
                           help="build a separate kit for explicit Slot0/DIRTY tests with checkpoints")
    lcd_modes.add_argument("--lcd-layout-trace", action="store_true",
                           help="build a separate hot-layout and brightness diagnostics kit")
    lcd_modes.add_argument("--lcd-ui-hot", action="store_true",
                           help="build a separate View 32 hot-load test kit")
    lcd_modes.add_argument("--lcd-ui-icons", action="store_true",
                           help="build the separate View 32 left badge diagnostic kit")
    parser.add_argument("--flight-diag", action="store_true",
                        help="Enable crash capture and UI event logs in a separate build directory")
    parser.add_argument("--no-write-trace", action="store_true",
                        help="omit ZVC_LCD_WRITE_TRACE for a compact release build")
    parser.add_argument("--menu-touch", action="store_true",
                        help="bundle optional menu-touch module and dormant boot gates")
    parser.add_argument("--zoom-lever", action="store_true",
                        help="bundle experimental FW 2.03-only zoom lever module (zero LD_PRELOAD input exports)")
    parser.add_argument("--zoom-probe", action="store_true",
                        help="Phase 1 read-only diagnostic probe mode for zoom lever (implies --zoom-lever)")
    parser.add_argument("--zoom-passthrough", action="store_true",
                        help="Phase 2 count-only input passthrough mode for zoom lever (implies --zoom-lever)")
    parser.add_argument("--zoom-dial-dryrun", action="store_true",
                        help="Phase 3 display-only virtual mode dial dry-run (implies --zoom-lever)")
    args = parser.parse_args()
    if sum(bool(x) for x in (args.zoom_probe, args.zoom_passthrough, args.zoom_dial_dryrun)) > 1:
        parser.error("--zoom-probe, --zoom-passthrough, and --zoom-dial-dryrun are mutually exclusive")
    if args.zoom_probe or args.zoom_passthrough or args.zoom_dial_dryrun:
        args.zoom_lever = True
    if args.zoom_lever:
        args.menu_touch = True
    OUT.mkdir(exist_ok=True)
    out = OUT
    diagnostic_flags = []
    if args.lcd_readonly:
        out = OUT / "lcd-readonly"
        diagnostic_flags = ["-DZVC_LCD_READONLY"]
    elif args.lcd_write_trace or args.lcd_layout_trace:
        out = OUT / ("lcd-layout-trace" if args.lcd_layout_trace else "lcd-write-trace")
        diagnostic_flags = ["-DZVC_LCD_WRITE_TRACE"]
    elif args.lcd_ui_hot:
        out = OUT / "lcd-ui-hot"
        diagnostic_flags = ["-DZVC_LCD_WRITE_TRACE"]
    elif args.lcd_ui_icons:
        out = OUT / ("lcd-ui-icons-release" if args.no_write_trace else "lcd-ui-icons-boot-gated")
        diagnostic_flags = (["-DZVC_LCD_ICONS", "-Oz"] if args.no_write_trace
                            else ["-DZVC_LCD_WRITE_TRACE", "-DZVC_LCD_ICONS", "-Oz"])
    if args.menu_touch:
        diagnostic_flags = [*diagnostic_flags, "-DZVC_MENU_TOUCH"]
    if args.zoom_lever:
        diagnostic_flags = [*diagnostic_flags, "-DZVC_ZOOM_LEVER"]
        if args.zoom_probe:
            diagnostic_flags = [*diagnostic_flags, "-DZVC_ZOOM_PROBE"]
            out = out / "zoom-probe-203"
        elif args.zoom_passthrough:
            diagnostic_flags = [*diagnostic_flags, "-DZVC_ZOOM_PASSTHROUGH"]
            out = out / "zoom-passthrough-203"
        elif args.zoom_dial_dryrun:
            diagnostic_flags = [*diagnostic_flags, "-DZVC_ZOOM_DIAL_DRYRUN"]
            out = out / "zoom-dial-dryrun-203"
        else:
            out = out / "zoom-lever-203"
    if args.flight_diag:
        diagnostic_flags.append("-DZVC_FLIGHT_DIAG")
        out = out / "flight-diag"
    out.mkdir(parents=True, exist_ok=True)
    install_dir = out / "manual-install"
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
    if args.reuse_prebuilt_module:
        prebuilt = BASE.parent / "prebuilt"
        manifest = json.loads((prebuilt / "manifest.json").read_text(encoding="utf-8"))
        module = (prebuilt / "zvc_fl4.ko").read_bytes()
        if manifest["files"]["zvc_fl4.ko"] != {
            "bytes": len(module), "sha256": hashlib.sha256(module).hexdigest(),
        }:
            parser.error("release kernel module does not match prebuilt/manifest.json")
    else:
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
    if version == 2 and not args.reuse_prebuilt_module:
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
    entries = (
        ("SD", ("enter", "draw", "confirm", "lang_text", "shortcut_init", "set_root",
                "menu_action", "menu_ok", "menu_exit", "menu_redraw", "product_entry")),
        ("LV", ("before_enter", "on_action", "on_exit", "on_cursor", "settings_value",
                "on_cs_custom_key", "open_lcd")),
    )
    # Preserve entry points called by external ARM trampolines and raw
    # assembly. The C call graph alone cannot describe these references.
    link_flags = []
    if args.lcd_ui_icons and args.no_write_trace:
        roots = [("zvc_sd_" if prefix == "SD" else "lv_") + name
                 for prefix, names in entries for name in names]
        roots.extend(("zvc_ui_binding", "g_lv", "zvc_lcd_boot_restore", "zvc_icon_bridge"))
        if args.menu_touch:
            roots.append("zvc_touch_bridge")
        if args.zoom_lever:
            roots.append("zvc_zoom_bridge")
        link_flags = ["-flto=1", "-flto-partition=one", "-fno-strict-aliasing",
                      *(f"-Wl,-u,{symbol}" for symbol in roots)]
    preload_so = out / "libzvc_preload.so"
    repro_flags = [
        f"-ffile-prefix-map={REPO_ROOT.as_posix()}=.",
        f"-ffile-prefix-map={REPO_ROOT}=.",
        f"-fdebug-prefix-map={REPO_ROOT.as_posix()}=.",
        f"-fdebug-prefix-map={REPO_ROOT}=.",
    ]
    run([arm_tool("gcc"), "-march=armv7-a", "-marm", "-mfpu=vfpv3", "-mfloat-abi=softfp",
         "-fPIC", "-fvisibility=hidden", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-stack-protector", "-nostdlib", "-shared", "-Wl,-z,text",
         "-Wl,-init,zvc_preload_init", "-Wl,-soname,libzvc_preload.so",
         "-Wl,--build-id=none", "-frandom-seed=libzvc_preload", *repro_flags,
         "-DZVC_SHARED_CRC", *diagnostic_flags, *link_flags,
         "src/zvc_boot/libzvc_preload.c", "src/zvc_boot/sd_update.c",
         "src/zvc_boot/pack_store.c", "src/zvc_boot/lcd_cal.c",
         "src/zvc_boot/lcd_cal_store.c", "src/zvc_boot/lcd_cal_runtime.c",
         "src/zvc_boot/menu_touch_loader.c", "src/zvc_boot/zoom_lever_loader.c",
         "src/lut_view/lut_view.c", "src/lut_view/lcd_ui_loader.c",
         "-o", preload_so.relative_to(REPO_ROOT).as_posix()], cwd=REPO_ROOT)

    # Verify dynamic header of libzvc_preload.so has INIT, ZERO NEEDED libs,
    # and ZERO exported Sony input interposition symbols!
    dyn = run([arm_tool("readelf"), "-d", preload_so])
    print("=== libzvc_preload.so DYNAMIC ===")
    print(dyn)
    assert "(INIT)" in dyn, "Missing DT_INIT!"
    assert "(NEEDED)" not in dyn, "Unexpected external library dependency!"
    assert not run([arm_tool("nm"), "-u", preload_so]).strip(), "Unresolved preload symbol"
    assert "R_ARM_" not in run([arm_tool("readelf"), "-Wr", preload_so]), "Unexpected preload relocation"
    dyn_syms = run([arm_tool("readelf"), "--dyn-syms", "-W", preload_so])
    for forbidden in ("snd_InfraInputEvent_to_InputServant", "InputService"):
        assert forbidden not in dyn_syms, f"Forbidden LD_PRELOAD input symbol exported: {forbidden}"

    # Boot needs internal symbol offsets. The camera only needs the dynamic
    # symbol table, so strip the upload copy after recording those offsets.
    preload_syms = nm_syms(preload_so)
    run([arm_tool("objcopy"), "--strip-unneeded",
         "--remove-section=.comment", "--remove-section=.ARM.attributes", preload_so])
    preload_data = preload_so.read_bytes()
    preload_limit = 131072
    if len(preload_data) > preload_limit:
        raise SystemExit(f"libzvc_preload.so exceeds the {preload_limit // 1024} KiB build size limit ({len(preload_data)} B)")
    print(f"libzvc_preload.so headroom: {preload_limit - len(preload_data)} B below {preload_limit} B cap")

    cfg = f"""#pragma once
#include <stdint.h>
#define ZVC_HAS_LCD_WORKER {int(not args.lcd_readonly)}u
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
    for name in ("menu_action", "menu_ok", "menu_exit", "menu_redraw", "product_entry"):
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
    if (text[1] or text[2] or text[6] & 2 or data[6] & 1 or text[4] != text[5]
            or not 0 < text[4] <= data[1] <= len(preload_data)):
        raise SystemExit("Unexpected preload executable segment layout")
    for prefix, names in entries:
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
    if args.lcd_ui_icons:
        gates_elf, gates_bin = out / "icon_gates.elf", out / "icon_gates.bin"
        run([arm_tool("gcc"), "-march=armv7-a", "-mthumb", "-nostdlib", "-static",
             "-Wl,-Ttext=0", "-Wl,-e,zvi_gate_resolver", "-Wl,--build-id=none",
             BASE / "lcd_icons/lcd_icon_gates.S", "-o", gates_elf])
        gates_syms = nm_syms(gates_elf)
        run([arm_tool("objcopy"), "-O", "binary", "-j", ".text", gates_elf, gates_bin])
        gates_data = gates_bin.read_bytes()
        if not 0 < len(gates_data) <= 192:
            raise SystemExit("Icon gates exceed the reserved cave")
        cfg += f"#define ICON_BRIDGE_SO {preload_syms['zvc_icon_bridge']:#x}u\n"
        for name in ("gate_resolver", "gate_normal", "gate_normal_grid", "gate_lookup", "gate_size", "orig_resolver", "orig_lookup",
                     "bridge_ptr", "resume_resolver", "resume_lookup", "native_size"):
            cfg += f"#define ICON_{name.upper()} {gates_syms['zvi_' + name] & ~1:#x}u\n"
        gates = ", ".join(hex(byte) for byte in gates_data)
        cfg += f"static const uint8_t icon_gates[] = {{ {gates} }};\n"
    if args.menu_touch:
        tg_elf, tg_bin = out / "touch_gates.elf", out / "touch_gates.bin"
        run([arm_tool("gcc"), "-march=armv7-a", "-mthumb", "-nostdlib", "-static",
             "-Wl,-Ttext=0", "-Wl,-e,zvt_gate_press", "-Wl,--build-id=none",
             BASE / "menu_touch/menu_touch_gates.S", "-o", tg_elf])
        tg_syms = nm_syms(tg_elf)
        run([arm_tool("objcopy"), "-O", "binary", "-j", ".text", tg_elf, tg_bin])
        tg_data = tg_bin.read_bytes()
        if not 0 < len(tg_data) <= 256:
            raise SystemExit("Touch gates exceed the reserved cave")
        cfg += f"#define TOUCH_BRIDGE_SO {preload_syms['zvc_touch_bridge']:#x}u\n"
        for name in ("gate_press", "gate_release", "gate_create_event",
                     "bridge_ptr", "resume_press", "resume_release", "resume_create_event"):
            cfg += f"#define TOUCH_{name.upper()} {tg_syms['zvt_' + name] & ~1:#x}u\n"
        tg_bytes = ", ".join(hex(byte) for byte in tg_data)
        cfg += f"static const uint8_t touch_gates[] = {{ {tg_bytes} }};\n"
    if args.zoom_lever and not args.zoom_probe:
        zg_elf, zg_bin = out / "zoom_gates.elf", out / "zoom_gates.bin"
        run([arm_tool("gcc"), "-march=armv7-a", "-mthumb", "-nostdlib", "-static",
             "-Wl,-Ttext=0", "-Wl,-e,zvl_gate_snd", "-Wl,--build-id=none",
             BASE / "zoom_lever/zoom_lever_gates.S", "-o", zg_elf])
        zg_syms = nm_syms(zg_elf)
        run([arm_tool("objcopy"), "-O", "binary", "-j", ".text", zg_elf, zg_bin])
        zg_data = zg_bin.read_bytes()
        if not 0 < len(zg_data) <= 1024:
            raise SystemExit(f"Zoom lever gates exceed reserved cave ({len(zg_data)} B)")
        cfg += f"#define ZOOM_BRIDGE_SO {preload_syms['zvc_zoom_bridge']:#x}u\n"
        for name in (
            "gate_snd", "gate_cb_panel", "gate_cb_direct", "gate_cb_convert",
            "gate_cb_direct_nu", "gate_cb_cap", "gate_cb_fmag", "gate_create",
            "orig_snd", "orig_cb_panel", "orig_cb_direct", "orig_cb_convert",
            "orig_cb_direct_nu", "orig_cb_cap", "orig_cb_fmag", "orig_create",
            "bridge_ptr", "resume_snd", "resume_panel", "lit_panel",
            "target_direct", "resume_direct", "target_convert", "resume_convert",
            "resume_cap", "resume_fmag", "resume_create",
        ):
            cfg += f"#define ZOOM_{name.upper()} {zg_syms['zvl_' + name] & ~1:#x}u\n"
        zg_bytes = ", ".join(hex(byte) for byte in zg_data)
        cfg += f"static const uint8_t zoom_gates[] = {{ {zg_bytes} }};\n"
    (out / "boot_cfg.h").write_text(cfg, encoding="utf-8", newline="\n")

    # 1) Build freestanding static ARM zvc_boot.elf
    boot_elf = out / "zvc_boot.elf"
    run([arm_tool("gcc"), "-march=armv7-a", "-marm", "-Os", "-ffreestanding", "-fno-builtin",
         "-fno-stack-protector", "-nostdlib", "-static", "-Wl,-e,_start",
         "-Wl,--build-id=none", "-frandom-seed=zvc_boot", *repro_flags,
         "-DZVC_BOOT_STORAGE", "-DZVC_SHARED_CRC",
         "-I", out.relative_to(REPO_ROOT).as_posix(),
         "src/zvc_boot/zvc_boot.c", "src/zvc_boot/pack_store.c",
         "-o", boot_elf.relative_to(REPO_ROOT).as_posix()], cwd=REPO_ROOT)
    # Strip host-dependent compiler metadata (.comment contains x86_64/arm64)
    # and static symbol tables so zvc_boot.elf is byte-identical across OSes.
    run([arm_tool("objcopy"), "--strip-all",
         "--remove-section=.comment", "--remove-section=.ARM.attributes", boot_elf])

    files["zvc_boot.elf"] = boot_elf.read_bytes()
    files["libzvc_preload.so"] = preload_data
    if args.lcd_ui_hot or args.lcd_ui_icons:
        files[LCD_UI_NAME] = build_lcd_ui(out / LCD_UI_NAME)
    if args.lcd_ui_icons:
        files[ICONS_NAME] = build_icons(out / "icons", runtime=True, trace=not args.no_write_trace)
        (out / PREVIEW_NAME).write_bytes((out / "icons" / PREVIEW_NAME).read_bytes())
        comparison = out / "icons" / COMPARE_NAME
        if comparison.is_file():
            (out / COMPARE_NAME).write_bytes(comparison.read_bytes())
    if args.menu_touch:
        touch_out = out / "zvc_menu_touch.bin"
        touch_cmd = [sys.executable, "-B", BASE / "menu_touch/build_touch.py", "--mtf2", "--framed", "--out", touch_out]
        if args.flight_diag:
            touch_cmd.append("--flight-diag")
        run(touch_cmd)
        files["zvc_menu_touch.bin"] = touch_out.read_bytes()
    if args.zoom_lever:
        zl_out = out / "zvc_zoom_lever.bin"
        zl_cmd = [sys.executable, "-B", BASE / "zoom_lever/build_zoom_lever.py", "--out", zl_out]
        if args.zoom_probe:
            zl_cmd.append("--probe")
        elif args.zoom_passthrough:
            zl_cmd.append("--passthrough")
        elif args.zoom_dial_dryrun:
            zl_cmd.append("--dial-dryrun")
        if args.flight_diag:
            zl_cmd.append("--flight-diag")
        run(zl_cmd)
        files["zvc_zoom_lever.bin"] = zl_out.read_bytes()
    write_install_set(files, install_dir, target_firmware=("2.03" if args.zoom_lever else None))
    (out / "release.json").write_text(json.dumps({"generation": release}, indent=2) + "\n", encoding="ascii", newline="\n")
    print(f"Manual install: copy the {len(files)} payload files from {install_dir} to /setting/zvc/")

    for f in (boot_elf, preload_so):
        b = f.read_bytes()
        print(f"{f.name}: {len(b)} bytes, md5={hashlib.md5(b).hexdigest()}")


if __name__ == "__main__":
    main()
