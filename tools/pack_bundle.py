"""Pack 1..18 selected .zvelook files in command-line order into ZVLOOK01."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile

from zve10_look_schema import pack_bundle, upgrade_legacy_bundle, validate_recipe

MAX_LOOKS = 18


def pack_files(paths, destination):
    if not 1 <= len(paths) <= MAX_LOOKS:
        raise ValueError(f"select 1..{MAX_LOOKS} .zvelook files")
    if destination.suffix.lower() != ".bin":
        raise ValueError("output must have a .bin extension")
    recipes = []
    for path in paths:
        if path.suffix.lower() != ".zvelook":
            raise ValueError(f"expected a .zvelook file: {path}")
        try:
            source = json.loads(path.read_text(encoding="utf-8-sig"))
            if not isinstance(source, dict):
                raise ValueError("expected a JSON object")
            recipe = validate_recipe(source)
            if "payload_sha256" in source and source["payload_sha256"] != recipe["payload_sha256"]:
                old = {k: v for k, v in recipe.items() if k != "payload_sha256"}
                if "coef" in source:
                    old["coef"] = source["coef"]
                payload = json.dumps(old, sort_keys=True, separators=(",", ":")).encode("utf-8")
                if source["payload_sha256"] != hashlib.sha256(payload).hexdigest():
                    raise ValueError("payload_sha256 differs from this recipe")
        except (OSError, ValueError) as exc:
            raise ValueError(f"{path}: {exc}") from exc
        recipes.append(recipe)
    return write_bundle(recipes, destination), recipes


def write_bundle(recipes, destination):
    if destination.suffix.lower() != ".bin":
        raise ValueError("output must have a .bin extension")
    bundle = pack_bundle(recipes)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as stream:
        temporary = Path(stream.name)
        stream.write(bundle)
    try:
        temporary.replace(destination)
    finally:
        temporary.unlink(missing_ok=True)
    return bundle


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("looks", nargs="*", type=Path)
    parser.add_argument("--upgrade-v1-bundle", type=Path,
                        help="convert an archived fixed bundle to v2 with zero deltas")
    parser.add_argument("-o", "--output", type=Path, default=Path("zve10_looks.bin"))
    args = parser.parse_args()
    try:
        if args.upgrade_v1_bundle:
            if args.looks or args.upgrade_v1_bundle.resolve() == args.output.resolve():
                raise ValueError("convert a single v1 bundle to a separate output")
            recipes = upgrade_legacy_bundle(args.upgrade_v1_bundle.read_bytes())
            bundle = write_bundle(recipes, args.output)
        else:
            bundle, recipes = pack_files(args.looks, args.output)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    stride, = struct.unpack_from("<I", bundle, 16)
    for slot, recipe in enumerate(recipes, 1):
        crc, = struct.unpack_from("<I", bundle, 20 + slot * stride - 4)
        print(f"{slot:2d} {recipe['id']}  {recipe['name']}  CRC32 {crc:08x}")
    crc, = struct.unpack_from("<I", bundle, len(bundle) - 4)
    print(f"{args.output}: {len(bundle)} bytes, CRC32 {crc:08x}, MD5 {hashlib.md5(bundle).hexdigest()}")


if __name__ == "__main__":
    main()
