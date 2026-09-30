#!/usr/bin/env python3
"""Same-session A/B of allocator libraries on chosen cases, by counters.

Every case runs once per library per repetition, interleaved, pinned to a few
cores, and each library reports its best repetition: nanoseconds, cycles and
instructions per operation and peak resident memory (min..max over repetitions).
A claim about a change needs a run like this, both libraries built with the same
flags; the host drifts by up to 2x between minutes, so only one session's numbers
compare.

    benchmarks/ab.py -l old=/tmp/old.so -l new=build/nano-benchmark/libnalloc.so \\
        -c 'map_of_strings/1024;handoff/176/real_time/threads:2' -r 5
"""

import argparse
import re
import subprocess
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def measure(bench, library, case, cpus, min_time):
    run = subprocess.run(
        ["taskset", "-c", cpus, "/usr/bin/time", "-f", "RSS %M", "env",
         f"LD_PRELOAD={library}", f"ALLOCATOR_EXPECT_LIBRARY={library}", str(bench),
         f"--benchmark_filter=^{re.escape(case)}$", f"--benchmark_min_time={min_time}"],
        capture_output=True, text=True)
    out = run.stdout + run.stderr
    row = re.search(r"^(\S+)\s+([\d.]+) ns\s+[\d.]+ ns\s+\d+(.*)$", out, re.M)
    if not row:
        return None

    def counter(name):
        found = re.search(rf"{name}=([\d.]+)(k?)", row.group(3))
        return float(found.group(1)) * (1000 if found.group(2) else 1) if found else 0.0

    rss = re.search(r"RSS (\d+)", out)
    return (float(row.group(2)), counter("cycles"), counter("instructions"),
            int(rss.group(1)) / 1024 if rss else 0.0)


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-b", "--bench", type=Path,
                   default=ROOT / "build/nano-benchmark/nalloc_bench")
    p.add_argument("-l", "--library", action="append", required=True,
                   help="name=path of a preload library; the first is the baseline")
    p.add_argument("-c", "--cases", required=True, help="benchmark names, ';' apart")
    p.add_argument("-r", "--repetitions", type=int, default=3)
    p.add_argument("--cpus", default="2,4,6,8", help="as for taskset")
    p.add_argument("--min-time", default="0.3s")
    args = p.parse_args()
    libraries = [tuple(item.split("=", 1)) for item in args.library]
    cases = args.cases.split(";")
    results = defaultdict(lambda: defaultdict(list))
    for _ in range(args.repetitions):
        for case in cases:
            for name, path in libraries:
                got = measure(args.bench, path, case, args.cpus, args.min_time)
                if got is None:
                    print(f"failed: {case} under {name}")
                else:
                    results[case][name].append(got)
    for case in cases:
        print(case)
        for name, _ in libraries:
            v = results[case][name]
            if v:
                print(f"  {name:10} ns {min(x[0] for x in v):11.1f}  "
                      f"cycles {min(x[1] for x in v):9.1f}  "
                      f"instr {min(x[2] for x in v):9.1f}  "
                      f"rss {min(x[3] for x in v):6.1f}..{max(x[3] for x in v):6.1f} MB")


if __name__ == "__main__":
    main()
