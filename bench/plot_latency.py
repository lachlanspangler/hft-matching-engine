#!/usr/bin/env python3
"""Plot a latency histogram CSV (latency_ns,count) as a distribution + CDF.

Generate the CSV from the benchmark, then render:

    ./build/bench --n 5000000 --engine array --csv lat.csv
    python3 bench/plot_latency.py lat.array.csv --out lat.png

Requires matplotlib (python3 -m pip install matplotlib).
"""

import argparse
import csv
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("csv", help="latency CSV produced by bench --csv")
    ap.add_argument("--out", default="latency.png", help="output image path")
    ap.add_argument("--clip-pct", type=float, default=99.9,
                    help="clip the x-axis at this percentile so the tail doesn't flatten the plot")
    args = ap.parse_args()

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        sys.exit("matplotlib not installed: python3 -m pip install matplotlib")

    ns, cnt = [], []
    with open(args.csv, newline="") as f:
        for row in csv.DictReader(f):
            ns.append(int(row["latency_ns"]))
            cnt.append(int(row["count"]))
    if not ns:
        sys.exit(f"no rows in {args.csv}")

    total = sum(cnt)
    cum, cdf = 0, []
    for c in cnt:
        cum += c
        cdf.append(100.0 * cum / total)

    # X clip so a few huge outliers don't squash the interesting mass.
    clip = ns[-1]
    for x, p in zip(ns, cdf):
        if p >= args.clip_pct:
            clip = x
            break

    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(8, 6))
    ax1.bar(ns, cnt, width=max(1, clip // 400))
    ax1.set_xlim(0, clip)
    ax1.set_title(f"Latency distribution (clipped at p{args.clip_pct})")
    ax1.set_xlabel("latency (ns)")
    ax1.set_ylabel("count")

    ax2.plot(ns, cdf)
    ax2.set_xlim(0, clip)
    ax2.set_ylim(0, 100)
    ax2.grid(True, alpha=0.3)
    ax2.set_title("Cumulative distribution")
    ax2.set_xlabel("latency (ns)")
    ax2.set_ylabel("cumulative %")

    fig.tight_layout()
    fig.savefig(args.out, dpi=110)
    print(f"wrote {args.out} ({total} samples)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
