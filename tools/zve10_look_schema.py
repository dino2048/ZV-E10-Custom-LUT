"""ZV-E10 Custom Look recipe schema (zve10-look/1), validator, and binary packer.

Aligns with Gen-4 A7C II (.a7look) & A7 IV (camera-look/2) contracts:
- Strict field & range validation (3x3 matrix, 8 coefs, 96-pt monotonic 10-bit Gamma, optional 5x9x9 grid)
- SHA-256 identity & CRC32 binary sealing (ZVLOOK01)
- Can export the 10 built-in Looks from fl4_data.h into standalone .zvelook JSON files + bundle.bin.
"""
import hashlib
import json
import re
import struct
import zlib
from pathlib import Path

SCHEMA = "zve10-look/1"
SCHEMA_V2 = "zve10-look/2"
BUNDLE_MAGIC = b"ZVLOOK01"
NUM_GAMMA = 96
NUM_GRID = 405
GRID_MASK = 0x007F7F7F
MAX_DYN_LOOKS = 18
BUNDLE_ENTRY_SIZE = 2156
BUNDLE_ENTRY_SIZE_V2 = 2204


REFERENCE_T = [-32] * 4 + [128] * 4


def static_coef24(effective: list[int]) -> list[int]:
    """Encode fitted effective values at the archived 2.02 reference T."""
    return [value - t for value, t in zip(effective, REFERENCE_T)] + [0] * 16


def validate_recipe(obj: dict, *, legacy_archive: bool = False) -> dict:
    schema = obj.get("schema")
    if schema != SCHEMA_V2 and not (legacy_archive and schema == SCHEMA):
        raise ValueError("unsupported recipe format; a 24-coefficient zve10-look/2 recipe is required")
    if (schema == SCHEMA_V2) != ("coef24" in obj):
        raise ValueError("coef24 is required for zve10-look/2 and forbidden in zve10-look/1")
    look_id = obj.get("id")
    name = obj.get("name")
    if not isinstance(look_id, str) or not isinstance(name, str) or "\0" in look_id + name:
        raise ValueError("id and name must be strings without embedded NULs")
    look_id, name = look_id.strip(), name.strip()
    if any(ord(char) < 32 or ord(char) == 127 for char in look_id + name):
        raise ValueError("id and name must not contain ASCII control characters")
    if not look_id or len(look_id.encode("utf-8")) > 31:
        raise ValueError("id must be 1..31 UTF-8 bytes")
    if not name or len(name.encode("utf-8")) > 63:
        raise ValueError("name must be 1..63 UTF-8 bytes")
    rev = obj.get("revision", 1)
    if type(rev) is not int or not 1 <= rev <= 0xFFFFFFFF:
        raise ValueError("revision must be a positive uint32")

    mat = obj.get("matrix")
    if not isinstance(mat, list) or len(mat) != 9 or not all(type(x) is int and -4096 <= x <= 4096 for x in mat):
        raise ValueError("matrix must be 9 int16 in [-4096, 4096]")

    coef = obj.get("coef")
    if schema == SCHEMA and (not isinstance(coef, list) or len(coef) != 8 or not all(type(x) is int and lo <= x <= hi for x, (lo, hi) in zip(coef, [(-256, 255)] * 4 + [(0, 255)] * 4))):
        raise ValueError("coef must contain four signed 9-bit and four unsigned 8-bit values")

    gamma = obj.get("gamma96")
    if not isinstance(gamma, list) or len(gamma) != NUM_GAMMA:
        raise ValueError("gamma96 must have 96 points")
    for i, v in enumerate(gamma):
        if type(v) is not int or not (0 <= v <= 1023):
            raise ValueError(f"gamma96[{i}]={v} out of [0, 1023]")
        if i > 0 and v < gamma[i - 1]:
            raise ValueError(f"gamma96 not monotonic at {i}: {v} < {gamma[i - 1]}")

    grid_enabled = obj.get("grid_enabled", False)
    if type(grid_enabled) is not bool:
        raise ValueError("grid_enabled must be a boolean")
    grid = obj.get("grid_1620", [])
    if grid_enabled:
        if not isinstance(grid, list) or len(grid) != NUM_GRID or not all(type(x) is int and x >= 0 and not x & ~GRID_MASK for x in grid):
            raise ValueError("grid_1620 must be 405 packed signed-7 triples with zero reserved bits")

    d = obj.get("defaults", {})
    if not isinstance(d, dict):
        raise ValueError("defaults must be an object")
    con, hlt, shd, fade, sat, str10 = (
        d.get(key, default) for key, default in (
            ("contrast", 0), ("highlights", 0), ("shadows", 0),
            ("fade", 0), ("saturation", 0), ("strength10", 10),
        )
    )
    if any(type(value) is not int for value in (con, hlt, shd, fade, sat, str10)):
        raise ValueError("adjustment defaults must be integers")
    if not (-9 <= con <= 9 and -9 <= hlt <= 9 and -9 <= shd <= 9 and -9 <= sat <= 9 and 0 <= fade <= 9 and 1 <= str10 <= 10):
        raise ValueError("defaults out of Gen-4 ZV-1M2 range")

    canonical = {
        "schema": schema,
        "id": look_id,
        "name": name,
        "revision": rev,
        "matrix": mat,
        "gamma96": gamma,
        "grid_enabled": grid_enabled,
        "grid_1620": grid if grid_enabled else [],
        "defaults": {
            "contrast": con,
            "highlights": hlt,
            "shadows": shd,
            "fade": fade,
            "saturation": sat,
            "strength10": str10,
        },
    }
    if schema == SCHEMA:
        canonical["coef"] = coef
    else:
        coef24 = obj["coef24"]
        if not isinstance(coef24, list) or len(coef24) != 24 or not all(
            type(x) is int and -32768 <= x <= 32767 for x in coef24
        ):
            raise ValueError("coef24 must contain 24 signed int16 values in base/delta1/delta2 order")
        canonical["coef24"] = coef24
        for i, base in enumerate(coef24[:8]):
            low, high = (-32640, 32640) if i < 4 else (-32768, 32512)
            if any(not low <= value <= high for value in
                   (base, base + coef24[8+i], base + coef24[16+i])):
                raise ValueError(f"coef24 endpoint {i + 1} overflows with camera correction")
    payload_bytes = json.dumps(canonical, sort_keys=True, separators=(",", ":")).encode("utf-8")
    canonical["payload_sha256"] = hashlib.sha256(payload_bytes).hexdigest()
    return canonical


def format_zvelook(rec: dict) -> str:
    """Format a validated .zvelook recipe cleanly (~13 lines, single-line arrays)."""
    lines = ["{"]
    items = list(rec.items())
    for idx, (k, v) in enumerate(items):
        comma = "," if idx < len(items) - 1 else ""
        lines.append(f'  {json.dumps(k, ensure_ascii=False)}: {json.dumps(v, ensure_ascii=False)}{comma}')
    lines.append("}")
    return "\n".join(lines) + "\n"


def pack_recipe_entry(recipe: dict, version: int = 2) -> bytes:
    """Pack a validated recipe into versioned binary entry for camera runtime."""
    r = validate_recipe(recipe, legacy_archive=version == 1)
    id_b = r["id"].encode("utf-8")[:31].ljust(32, b"\x00")
    name_b = r["name"].encode("utf-8")[:63].ljust(64, b"\x00")
    d = r["defaults"]
    if version not in (1, 2) or (version == 1 and "coef24" in r):
        raise ValueError("recipe requires a version 2 bundle")
    flags = int(r["grid_enabled"]) | (2 if "coef24" in r else 0)
    hdr = struct.pack(
        "<32s64sIIbbbbBB2x",
        id_b, name_b, r["revision"], flags,
        d["contrast"], d["highlights"], d["shadows"], d["saturation"],
        d["fade"], d["strength10"],
    )
    mat_b = struct.pack("<9h2x", *r["matrix"])
    coef_b = struct.pack("<8h", *r["coef"]) if version == 1 else bytes(16)
    gam_b = struct.pack("<96I", *r["gamma96"])
    grid_vals = r["grid_1620"] if r["grid_enabled"] else [0] * NUM_GRID
    grid_b = struct.pack("<405I", *grid_vals)
    body = hdr + mat_b + coef_b + gam_b + grid_b
    if version == 2:
        body += struct.pack("<24h", *r["coef24"])
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<I", crc)


def pack_bundle(recipes: list[dict]) -> bytes:
    if not 1 <= len(recipes) <= MAX_DYN_LOOKS:
        raise ValueError(f"bundle requires 1..{MAX_DYN_LOOKS} recipes")
    validated = [validate_recipe(recipe) for recipe in recipes]
    if len({r["id"] for r in validated}) != len(validated):
        raise ValueError("duplicate look ID")
    entries = [pack_recipe_entry(r) for r in validated]
    hdr = struct.pack("<8sIII", BUNDLE_MAGIC, 2, len(entries), BUNDLE_ENTRY_SIZE_V2)
    body = hdr + b"".join(entries)
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def upgrade_legacy_bundle(raw: bytes) -> list[dict]:
    """Convert historical v1 on the host at the archived reference T."""
    if len(raw) < 24:
        raise ValueError("invalid v1 bundle header")
    magic, version, count, stride = struct.unpack_from("<8sIII", raw)
    if ((magic, version, stride) != (BUNDLE_MAGIC, 1, BUNDLE_ENTRY_SIZE) or
            not 1 <= count <= MAX_DYN_LOOKS or len(raw) != 24 + count * stride or
            zlib.crc32(raw[:-4]) != struct.unpack_from("<I", raw, len(raw) - 4)[0]):
        raise ValueError("invalid v1 bundle header, length or CRC")
    recipes = []
    for slot in range(count):
        start = 20 + slot * stride
        entry = raw[start:start + stride]
        ident, name, revision, flags, *adjust = struct.unpack_from("<32s64sIIbbbbBB2x", entry)
        recipe = {
            "schema": SCHEMA, "id": ident.rstrip(b"\0").decode(),
            "name": name.rstrip(b"\0").decode(), "revision": revision,
            "matrix": list(struct.unpack_from("<9h", entry, 112)),
            "coef": list(struct.unpack_from("<8h", entry, 132)),
            "gamma96": list(struct.unpack_from("<96I", entry, 148)),
            "grid_enabled": bool(flags & 1),
            "grid_1620": list(struct.unpack_from("<405I", entry, 532)) if flags & 1 else [],
            "defaults": dict(zip(("contrast", "highlights", "shadows", "saturation", "fade", "strength10"), adjust)),
        }
        if pack_recipe_entry(recipe, version=1) != entry:
            raise ValueError(f"invalid v1 entry at slot {slot + 1}")
        recipes.append(validate_recipe(dict(recipe, schema=SCHEMA_V2,
                                            coef24=static_coef24(recipe["coef"]))))
    return recipes


def export_from_fl4_header(fl4_h: Path, out_dir: Path) -> list[Path]:
    """Parse fl4_data.h and emit .zvelook JSON files + binary bundle."""
    text = fl4_h.read_text(encoding="utf-8")
    m_sec = text.split("LOOK_COEF")[0]
    c_sec = text.split("LOOK_COEF")[1].split("STOCK_GAMMA")[0]

    def parse_rows(sec):
        rows = []
        for m in re.finditer(r"/\*\s*\d+:\s*(\w+)[^*]*\*/\s*\{\s*([^}]+)\}", sec):
            rows.append((m.group(1), [int(x.strip()) for x in m.group(2).split(",")]))
        return rows

    def parse_u32(sym):
        m = re.search(rf"{sym}\[[^\]]+\][^{{]*\{{([^}}]+)\}}", text)
        return [int(x.strip().rstrip("u"), 0) for x in m.group(1).split(",") if x.strip()]

    mats = parse_rows(m_sec)
    coefs = parse_rows(c_sec)
    stock_g = parse_u32("STOCK_GAMMA")
    fl_g = parse_u32("FL_GAMMA")
    grid_30004 = parse_u32("ZV1M2_GRID_30004_1620")

    out_dir.mkdir(parents=True, exist_ok=True)
    written = []
    recipes = []
    for i, ((name, mat), (_, coef)) in enumerate(zip(mats, coefs)):
        is_grid = name in ("ST", "PT", "NT", "VV")
        rec = validate_recipe({
            "schema": SCHEMA_V2,
            "id": f"zv1m2-{name.lower()}",
            "name": name,
            "revision": 1,
            "matrix": mat,
            "coef24": static_coef24(coef),
            "gamma96": fl_g if name == "FL" else stock_g,
            "grid_enabled": is_grid,
            "grid_1620": grid_30004 if is_grid else [],
            "defaults": {"contrast": 0, "highlights": 0, "shadows": 0, "fade": 0, "saturation": 0, "strength10": 10},
        })
        p = out_dir / f"{i+1:02d}_{name}.zvelook"
        p.write_text(format_zvelook(rec), encoding="utf-8")
        written.append(p)
        recipes.append(rec)

    (out_dir / "zve10_looks.bin").write_bytes(pack_bundle(recipes))
    return written
