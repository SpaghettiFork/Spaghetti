#!/usr/bin/env python3
"""Aggregate scheduler-bench stdout lines by workload.

Reads lines printed by test/scheduler-bench.c (from files given as
arguments, or stdin) and reports, per workload and metric, the median
and interquartile range across runs.  The run is the independent
unit; samples within a run are not pooled across runs.
"""

import re
import statistics
import sys
from collections import defaultdict

FIELDS = (
    "p50_ms",
    "p95_ms",
    "slot_p95_ms",
    "max_ms",
    "fill_requests_per_second",
    "jain_fairness",
)

LINE_RE = re.compile(
    r"^(\S+) probes=\d+ missed=\d+ "
    r"p50_ms=([\d.]+) p95_ms=([\d.]+) slot_p95_ms=([\d.]+) max_ms=([\d.]+)$"
)
FILL_RE = re.compile(
    r"^fill_requests_per_second=([\d.]+) jain_fairness=([\d.]+)")


def summarize(values):
    values = sorted(values)
    if len(values) == 1:
        return values[0], values[0], values[0]
    q1, median, q3 = statistics.quantiles(values, n=4, method="inclusive")
    return q1, median, q3


def main():
    runs = defaultdict(lambda: defaultdict(list))
    sources = sys.argv[1:] or [None]
    pending = None

    def feed(lines):
        nonlocal pending
        for line in lines:
            line = line.strip()
            match = LINE_RE.match(line)
            if match:
                workload = match.group(1)
                for name, value in zip(FIELDS[:4], match.groups()[1:]):
                    runs[workload][name].append(float(value))
                pending = workload
                continue
            match = FILL_RE.match(line)
            if match and pending is not None:
                for name, value in zip(FIELDS[4:], match.groups()):
                    runs[pending][name].append(float(value))
                pending = None

    for source in sources:
        if source is None:
            feed(sys.stdin)
        else:
            with open(source) as stream:
                feed(stream)

    for workload in sorted(runs):
        print(f"{workload}:")
        for name in FIELDS:
            values = runs[workload][name]
            if not values:
                continue
            q1, median, q3 = summarize(values)
            print(f"  {name}: n={len(values)} median={median:.3f} "
                  f"iqr=[{q1:.3f}, {q3:.3f}]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
