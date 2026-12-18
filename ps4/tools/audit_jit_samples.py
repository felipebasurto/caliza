#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarize EE JIT concentration from private EE profiles without exporting addresses."""
import argparse
from collections import Counter, defaultdict
import eeprof


def summarize(info, samples, registrations, lo, hi):
    pages = defaultdict(list)
    by_address = Counter()
    areas = Counter()
    lengths = Counter()
    pending = iter(sorted(registrations, key=lambda entry: entry[2]))
    current = next(pending, None)
    for index, pc in sorted(samples.items()):
        if not lo <= index < hi:
            continue
        if not 0 <= pc - info["code_base"] < info["code_size"]:
            areas["outside JIT"] += 1
            continue
        while current and current[2] <= index:
            start, size = current[:2]
            for page in range(start >> 8, ((start + size - 1) >> 8) + 1):
                pages[page].append(current)
            current = next(pending, None)
        # Match the most recent registration covering this sample, including reused addresses.
        for start, size, _, key, group, name in reversed(pages[pc >> 8]):
            if 0 <= pc - start < size:
                areas[group or "named"] += 1
                if group == "EE" and key:
                    by_address[key] += 1
                    lengths["<=64" if size <= 64 else "65-128" if size <= 128 else "129-256" if size <= 256 else ">256"] += 1
                break
        else:
            areas["unregistered"] += 1
    return areas, by_address, lengths


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile")
    parser.add_argument("--from", type=int, dest="lo", default=0)
    parser.add_argument("--to", type=int, dest="hi", default=1 << 62)
    args = parser.parse_args()
    info, samples, jit, _ = eeprof.load(args.profile)
    areas, blocks, lengths = summarize(info, samples, jit, args.lo, args.hi)
    total = sum(areas.values())
    if not total:
        parser.error("empty sample window")
    print(total, "samples")
    for group, n in areas.most_common():
        print(f"{group}: {n} ({100*n/total:.2f}%)")
    print(len(blocks), "distinct sampled EE blocks")
    for count in (1, 10, 100):
        print(f"top {count} EE blocks: {100*sum(n for _, n in blocks.most_common(count))/total:.2f}% of all samples")
    print("EE samples by generated block length in bytes:", dict(lengths))
