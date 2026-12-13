"""Rank exact mesh and pixel pairs by total direct-queue GPU time in a saved log."""
import argparse
from collections import Counter
from pathlib import Path
import re


def rank(lines):
    windows = {}
    for line in lines:
        _, marker, record = line.partition(b"GPU passes ")
        if not marker:
            continue
        window, queue, frames, hz, kinds, offset, payload = record.rstrip(b"\r\n").split(b" ", 6)
        meta = tuple(map(int, (queue, frames, hz, kinds)))
        old, rows = windows.setdefault(int(window), (meta, []))
        if old != meta or int(offset) != len(rows) or min(meta[1:]) <= 0:
            raise ValueError("invalid GPU pass chunk")
        while payload:
            head, data = payload.split(b":", 1)
            ticks, count, peak, size = map(int, head.split())
            if not (0 < size <= len(data) and count > 0 and 0 <= peak <= ticks <= count * peak):
                raise ValueError("invalid GPU pass row")
            rows.append((data[:size], ticks))
            payload = data[size:]
    total = Counter()
    frames = 0
    for (queue, n, hz, kinds), rows in windows.values():
        if len(rows) != kinds:
            raise ValueError("incomplete GPU pass window")
        if queue or len(rows) < 800 or sum(t for _, t in rows) * 1000 < 30 * n * hz:
            continue
        frames += n
        for label, ticks in rows:
            match = re.fullmatch(rb"draws: mesh ([a-f0-9]{16}) \+ pixel ([a-f0-9]{16})", label)
            if match and ticks:
                total[match.groups()] += ticks * 1000 / hz
    if not total:
        raise ValueError("no timed mesh pairs in busy graphics windows")
    return [(a.decode(), b.decode(), cost / frames) for (a, b), cost in total.most_common()]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with args.log.open("rb") as src:
        pairs = rank(src)
    with args.output.open("x", encoding="ascii") as dst:
        for mesh, pixel, _ in pairs:
            print(mesh, pixel, file=dst)
    print(f"{len(pairs)} timed pairs, {sum(row[2] for row in pairs):.3f} ms/frame")
