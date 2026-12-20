"""Summarize buffered FW 2.03 dial traces. Durations in ms, angles in degrees."""
import argparse
import json
import math
import re
import statistics
from pathlib import Path


def reports(text):
    """Ignore old summary logs. Reject partial records instead of joining gestures."""
    header, rows = None, []
    for line in text.splitlines():
        if not line.startswith(("#", "@")):
            continue
        if not re.fullmatch(r"[#@][a-fA-F0-9]{72}", line):
            raise ValueError("invalid or incomplete trace row")
        values = tuple(int(line[i:i+8], 16) for i in range(1, 73, 8))
        if line[0] == "#":
            if header is not None or not 1 <= values[1] <= 112:
                raise ValueError("invalid or incomplete trace header")
            header, rows = values, []
        elif header is None:
            raise ValueError("orphan trace row")
        else:
            rows.append(values)
            if len(rows) == header[1]:
                yield summarize(header, rows)
                header = None
    if header is not None:
        raise ValueError("truncated gesture")


def distribution(values):
    if not values:
        return None
    ordered = sorted(values)
    return dict(mean=round(statistics.mean(values), 3),
                p95=ordered[math.ceil(len(values)*0.95)-1],
                p99=ordered[math.ceil(len(values)*0.99)-1], maximum=ordered[-1])


def summarize(header, rows):
    number, n, total, first, init, cached, submitted, failures, wait = header
    gaps, slow, entries, angles = [], [], [], []
    coalesced = 0
    last = None
    for i, row in enumerate(rows):
        entry, gap, native, state, draw, blit, elapsed, packed, cpu = row
        flags = packed >> 24
        if not flags & 1:  # Exclude release, stationary settle and rejection.
            last = None
            continue
        coalesced += bool(flags & 8)
        if i and rows[i-1][7] >> 24 & 1:
            entries.append(gap / 1000)
        if not flags & 2:
            continue
        if last is not None:
            prev = rows[last]
            wall = (entry - prev[0]) & 0xffffffff
            interval = wall + elapsed - prev[6]
            gaps.append(interval / 1000)
            # Sign extend the low 24 bits before measuring across a full turn.
            angle = (packed & 0xffffff) - ((packed & 0x800000) << 1)
            prior = (prev[7] & 0xffffff) - ((prev[7] & 0x800000) << 1)
            angles.append(abs((angle - prior + 180000) % 360000 - 180000) / 1000)
            if interval > 50000:
                # Partition this exact interval, including unsuccessful callbacks.
                window = rows[last+1:i+1]
                outside = interval - sum(r[6] for r in window)
                cpu_delta = None if 0xffffffff in (cpu, prev[8]) else (
                    ((cpu - prev[8]) & 0xffffffff) / 1000)
                slow.append(dict(frame=i+1, gap=interval/1000, callbacks=len(window),
                                 coalesced=sum(bool(r[7] & (8 << 24)) for r in window),
                                 unmeasured_between_callbacks=outside/1000,
                                 entry_to_entry_wall=wall/1000, entry_to_entry_cpu=cpu_delta,
                                 failed_blits=sum(bool(r[7] & (4 << 24)) for r in window),
                                 **{key: sum(r[col] for r in window)/1000
                                    for col, key in enumerate(
                                        ("native", "state", "render", "blit", "total"), 2)}))
        last = i
    return dict(gesture=number, sampled=n, visible_callbacks=total, truncated=total > n,
                submitted=submitted, failures=failures, first_submit=first if submitted else None,
                input_to_first_tick=wait, initialization=init/1000, cache=bool(cached),
                held_callback_gap=distribution(entries), held_submit_gap=distribution(gaps),
                held_coalesced=coalesced, under_15=sum(g < 15 for g in gaps),
                over_80=sum(g > 80 for g in gaps),
                angle_step_sd_deg=round(statistics.pstdev(angles), 4) if angles else None,
                held_intervals=len(gaps), over_50=len(slow), slow=slow)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    results = list(reports(args.log.read_text(encoding="ascii")))
    if not results:
        parser.error("no frame traces found (requires stage 10 or later timing build)")
    print(json.dumps(results, indent=2))
