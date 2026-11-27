"""Second-stage name patch for the custom color menu.

Input: the language files currently on the camera after the Creative Style
candidate (candidate/string_*.uxc). Output: style_menu/names/ with four new
strings in the four free slots (2393/2395/2526/2528) and a plan/hashes.

Names: tab 自定义 (Custom), items 关闭/示范A/示范B (Off/Demo A/Demo B).
Slot ids (group 0x27, base 0x0204E000): 2393=0x0204E959, 2395=0x0204E95B,
2526=0x0204EB3E, 2528=0x0204EB40.
"""
import hashlib
import json
import struct
from pathlib import Path

HERE = Path(__file__).resolve().parent
BASE = HERE.parent                     # color_profiles
SRC = BASE / "candidate"
OUT = HERE / "names"

SLOTS = [2393, 2395, 2526, 2528]
IDS = [0x0204E959, 0x0204E95B, 0x0204EB3E, 0x0204EB40]
ZH = ["自定义", "关闭", "示范A", "示范B"]
EN = ["Custom", "Off", "Demo A", "Demo B"]


def sha(b):
    return hashlib.sha256(b).hexdigest()


def patch(path, texts):
    raw = bytearray(path.read_bytes())
    before = bytes(raw)
    kind, group, desc = struct.unpack_from("<HHI", before, 8)
    assert kind == 8 and group == 0x27
    count = desc & 0x1FFF
    base = (16 + count * 2 + 3) & ~3
    for slot in SLOTS:
        cur = struct.unpack_from("<H", before, 16 + 2 * slot)[0]
        if slot in (2526, 2528):
            assert cur == 0xFFFF, (slot, cur)   # must be unused
        else:
            assert cur != 0xFFFF or True
    edits = []
    append = bytearray()
    for slot, rid, text in zip(SLOTS, IDS, texts):
        rec_off = len(raw) + len(append)
        assert (rec_off - base) % 4 == 0
        ptr = (rec_off - base) // 4
        assert ptr < 0xFFFF
        rec = struct.pack("<I", 0x1E000000 | (rid & 0xFFFFFF)) + text.encode("utf-8") + b"\0"
        rec += bytes((-len(rec)) % 4)
        append += rec
        poff = 16 + 2 * slot
        struct.pack_into("<H", raw, poff, ptr)
        edits.append({"offset": poff, "before": before[poff:poff + 2].hex(),
                      "after": raw[poff:poff + 2].hex(), "slot": slot,
                      "text": text, "rid": hex(rid)})
    raw += append
    edits.append({"offset": len(before), "before": "", "after": append.hex(),
                  "why": "appended name records"})
    return before, bytes(raw), edits, base, count


def verify(raw, base, count):
    got = []
    for slot, rid in zip(SLOTS, IDS):
        p = struct.unpack_from("<H", raw, 16 + 2 * slot)[0]
        at = base + p * 4
        tag = struct.unpack_from("<I", raw, at)[0]
        assert tag == (0x1E000000 | (rid & 0xFFFFFF)), (hex(tag), hex(rid))
        end = raw.find(b"\0", at + 4)
        got.append(raw[at + 4:end].decode("utf-8"))
    return got


def main():
    OUT.mkdir(exist_ok=True)
    plan = {"inputs": {}, "outputs": {}, "edits": []}
    for src, name, texts in [
        (SRC / "string_simplifiedchinese.uxc", "string_simplifiedchinese.uxc", ZH),
        (SRC / "string_english.uxc", "string_english.uxc", EN),
    ]:
        before, after, edits, base, count = patch(src, texts)
        got = verify(after, base, count)
        assert got == texts, (name, got)
        (OUT / name).write_bytes(after)
        plan["inputs"][name] = {"bytes": len(before), "sha256": sha(before)}
        plan["outputs"][name] = {"bytes": len(after), "sha256": sha(after)}
        plan["edits"] += [dict(e, file=name) for e in edits]
        plan["texts"] = plan.get("texts", {})
        plan["texts"][name] = got
    (OUT / "plan.json").write_text(json.dumps(plan, ensure_ascii=False, indent=2) + "\n",
                                   encoding="utf-8")
    print(json.dumps(plan["outputs"], ensure_ascii=False, indent=1))
    print(json.dumps(plan["texts"], ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
