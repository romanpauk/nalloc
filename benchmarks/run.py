#!/usr/bin/env python3
"""nalloc bench: run nalloc_bench, pressure_probe, thread_probe and a few real
programs under several allocators and write a report.

Every case runs in a fresh process for every allocator, selected by LD_PRELOAD
and checked by the benchmark itself, with address space randomization off.
Runs go side by side on separate cores (see schedule), the runs of one case
together; --serial runs one at a time. Every number of a case comes from its
best repetition. The report lists every case where
another allocator's best is faster than nalloc's by more than nalloc's own
noise, with the counters that differ.

    benchmarks/run.py                       # every case, default allocators
    benchmarks/run.py --quick               # one repetition, short runs
    benchmarks/run.py --filter 'larson|rolling' -a nalloc=build/x/libnalloc.so
"""

import argparse
import csv
import datetime
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SEARCH = ["/lib64", "/usr/lib64", "/usr/lib/x86_64-linux-gnu",
          "/usr/lib/aarch64-linux-gnu", "/usr/local/lib", "/usr/lib"]
# Allocators used when none are given: the copy the benchmark build made
# (allocators/NAME/lib/FILE), else the system's. glibc is the system allocator,
# without a preload.
DEFAULTS = [("jemalloc", "libjemalloc.so", "libjemalloc.so.2"),
            ("mimalloc", "libmimalloc.so", "libmimalloc.so.2"),
            ("gperftools", None, "libtcmalloc_minimal.so.4")]
COUNTERS = ["instructions", "cycles", "branch_misses", "l1d_misses",
            "l2_misses", "dtlb_misses", "minor_faults"]
# A counter explains a gap when nalloc's exceeds the other's by this much per
# operation, and by 10%.
MEANINGFUL = {"instructions": 2, "cycles": 2, "branch_misses": 0.02,
              "l1d_misses": 0.05, "l2_misses": 0.02, "dtlb_misses": 0.01,
              "minor_faults": 0.001}
PRESSURE = [(1, "1 10000000 512 32 3"), (4, "4 10000000 512 32 3"),
            (8, "8 10000000 512 32 3"), (16, "16 10000000 512 32 3")]
# --quick: one case of each kind, about a minute for five allocators.
QUICK = [
    "allocation/local/16/64/real_time/threads:1",
    "allocation/local/16/64/real_time/threads:4",
    "allocation/local/176/64", "allocation/local/8192/64",
    "allocation/local/2176/64/real_time/threads:1",
    "allocation/local/65537/16/real_time/threads:1",
    "allocation/local/1000000/16", "allocation/local/4000000/1",
    "allocation/touched/176/64/real_time/threads:1", "allocation/phase/0/64",
    "allocation/resize/2177/64", "allocation/calloc/4096/64",
    "allocation/aligned/64/64/64", "rolling/16/real_time/threads:1",
    "rolling/0/real_time/threads:1", "rolling/0/real_time/threads:4",
    "handoff/176/real_time/threads:2", "producer_consumer/threads:4/manual_time",
    "larson/threads:4/manual_time", "thread_churn/threads:4/manual_time",
    "false_sharing/scratch/threads:4/manual_time",
    "fill_and_drain<set_t>/1024", "rolling<unordered_t>/1024",
    "map_of_strings/1024", "latency",
]
# Real programs, as shell commands; {programs} is benchmarks/programs and
# {text}, {json}, {graph} and {repo} are files generated before they run, the
# same every time (FIXTURES). A third element names the program a case needs:
# without it the case is left out.
PROGRAMS = [
    ("clang++ -O2", "clang++ -std=c++20 -O2 -c {programs}/compile.cc "
                    "-o /dev/null"),
    ("g++ -O2", "g++ -std=c++20 -O2 -c {programs}/compile.cc -o /dev/null"),
    ("clang++ -O2, templates", "clang++ -std=c++20 -O2 -c "
                               "{programs}/templates.cc -o /dev/null"),
    ("g++ -O2, templates", "g++ -std=c++20 -O2 -c {programs}/templates.cc "
                           "-o /dev/null"),
    ("python", "python3 {programs}/objects.py"),
    ("python, PYTHONMALLOC=malloc",
     "PYTHONMALLOC=malloc python3 {programs}/objects.py"),
    ("gawk word count",
     "gawk '{for (i = 1; i <= NF; i++) c[$i]++} END {print length(c)}' {text}"),
    ("perl word count",
     "perl -ne 'for (split) {$c{$_}++} END {print scalar keys %c}' {text}"),
    ("sort and count words, piped",
     "tr -s ' ' '\\n' < {text} | sort -S 1G | uniq -c | sort -rn | head -3"),
    ("xz round trip", "xz -1 -T1 -c {text} | xz -d | wc -c"),
    ("perl, nested data", "perl {programs}/nested.pl", "perl"),
    ("python, JSON", "python3 {programs}/json_objects.py", "python3"),
    ("python, JSON, PYTHONMALLOC=malloc",
     "PYTHONMALLOC=malloc python3 {programs}/json_objects.py", "python3"),
    ("lua", "lua {programs}/objects.lua", "lua"),
    ("php, USE_ZEND_ALLOC=0", "USE_ZEND_ALLOC=0 php {programs}/objects.php",
     "php"),
    ("jq", "jq -c '[.[] | select(.id % 3 == 0) | {name, n: (.tags | length), "
           "s: (.nested.y | tonumber)}] | length' {json}", "jq"),
    ("graphviz dot", "dot -Tplain {graph}", "dot"),
    ("git pack-objects, 4 threads",
     "git -C {repo} rev-list --objects --all | git -C {repo} pack-objects "
     "--stdout --threads=4 --window=50", "git"),
]
# perf events for the programs, by report key, in order of preference: the
# first six the host's perf knows, so that they fit the core's counters and
# are counted without sharing them.
PROGRAM_EVENTS = {"instructions": "instructions:u", "cycles": "cycles:u",
                  "l2_misses": "cache-misses:u",
                  "dtlb_misses": "dTLB-load-misses:u",
                  "dram_fills": "ls_dmnd_fills_from_sys.dram_io_all:u",
                  "branch_misses": "branch-misses:u",
                  "l1d_misses": "L1-dcache-load-misses:u"}
TIME_LINE = re.compile(r"^TIME ([\d.]+) ([\d.]+) ([\d.]+) (\d+) (\d+) (\d+) "
                       r"(\d+) (\d+)$", re.M)
# Single-thread cases bound by memory, and latency, which faults pages in, run
# alone: side by side, they slow down with whatever runs next to them.
SOLO = (r"^(fill_and_drain|rolling|map_of_strings)\b.*/(65536|131072)$"
        r"|^latency$")
# thread_probe: threads and objects per batch, few and many.
THREAD_RUNS = [(64, 16), (128, 4096)]
THREAD_RUNS_QUICK = [(128, 4096)]
# Pressure in a quick run, once rather than every repetition.
PRESSURE_QUICK = [(4, "4 1000000 128 16 2")]
# Cases that need longer than --min-time, by pattern, in full and quick runs:
# latency must outlast the delays after which allocators give memory back, and
# rolling over large sizes with more threads than cores spends a short run
# touching fresh memory.
MIN_TIME = {r"^latency$": ("2s", "0.5s"),
            r"^rolling/0/real_time/threads:(32|64)$": ("1s", "1s")}


def parse_args():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--build", default=ROOT / "build/nano-benchmark", type=Path,
                   help="build directory with nalloc_bench and libnalloc.so")
    p.add_argument("-a", "--allocator", action="append", default=[],
                   metavar="NAME=PATH",
                   help="an allocator to preload; PATH empty for the system "
                        "allocator (default: nalloc, glibc and those found of "
                        "jemalloc, mimalloc and gperftools tcmalloc)")
    p.add_argument("-r", "--repetitions", type=int, default=2)
    p.add_argument("-f", "--filter", default="",
                   help="regular expression selecting cases")
    p.add_argument("--min-time", default="0.1s",
                   help="minimum time per case (Google Benchmark syntax)")
    p.add_argument("--serial", action="store_true",
                   help="one run at a time instead of side by side on "
                        "separate cores")
    p.add_argument("--quick", action="store_true",
                   help="a minute and a half: one case of each kind, three "
                        "repetitions of 0.1 s, one short pressure run")
    p.add_argument("--no-pressure", action="store_true",
                   help="skip the pressure_probe and thread_probe runs")
    p.add_argument("--cpus", help="CPUs to use, as for taskset (default: all "
                                  "this process may use)")
    p.add_argument("--threshold", type=float, default=0.03,
                   help="a gap is nalloc slower by more than this fraction "
                        "and than the spread of its runs")
    p.add_argument("--out", type=Path,
                   help="report directory (default: build/reports/DATE-COMMIT)")
    args = p.parse_args()
    if args.quick:
        args.repetitions = 3
        args.min_time = "0.1s"
    return args


def run(command, **kwargs):
    return subprocess.run(command, capture_output=True, text=True, **kwargs)


def git(*arguments):
    result = run(["git", "-C", str(ROOT), *arguments])
    return result.stdout.strip() if result.returncode == 0 else ""


def find_library(name):
    for directory in SEARCH:
        path = Path(directory) / name
        if path.exists():
            return str(path)
    return None


def serves_malloc(bench, path):
    """Whether preloading path makes it the provider of malloc and free, as
    the benchmark checks; some packages ship only prefixed functions."""
    result = run([str(bench), "--benchmark_list_tests"], env=environment(path))
    return result.returncode == 0


def allocators(args, bench):
    chosen = []
    for spec in args.allocator:
        name, _, path = spec.partition("=")
        if path and not Path(path).exists():
            sys.exit(f"no such library: {path}")
        chosen.append((name, str(Path(path).resolve()) if path else ""))
    if not chosen:
        nalloc = args.build / "libnalloc.so"
        if not nalloc.exists():
            sys.exit(f"missing {nalloc}: cmake --preset benchmark && "
                     "cmake --build --preset benchmark")
        chosen = [("nalloc", str(nalloc.resolve())), ("glibc", "")]
        for name, built, system in DEFAULTS:
            path = args.build / "allocators" / name / "lib" / (built or "-")
            path = str(path) if path.exists() else find_library(system)
            if path:
                chosen.append((name, path))
    usable = []
    for name, path in chosen:
        if serves_malloc(bench, path):
            usable.append((name, path))
        else:
            print(f"skipping {name}: preloading {path} does not replace "
                  "malloc", file=sys.stderr)
    return usable


def describe(path):
    """Hash and, where the package manager knows it, the package."""
    if not path:
        return {"sha256": "", "package": platform.libc_ver()[1] and
                "glibc " + platform.libc_ver()[1]}
    digest = hashlib.sha256(Path(path).read_bytes()).hexdigest()
    package = ""
    for query in (["rpm", "-qf", path], ["dpkg", "-S", path]):
        if shutil.which(query[0]):
            result = run(query)
            if result.returncode == 0:
                package = result.stdout.strip().splitlines()[0]
                break
    return {"sha256": digest, "package": package}


def cpu_cores(allowed):
    """Allowed CPUs grouped by physical core."""
    by_core = {}
    for cpu in sorted(allowed):
        topology = Path(f"/sys/devices/system/cpu/cpu{cpu}/topology")
        try:
            key = ((topology / "physical_package_id").read_text().strip(),
                   (topology / "core_id").read_text().strip())
        except OSError:
            key = ("", str(cpu))
        by_core.setdefault(key, []).append(cpu)
    return list(by_core.values())


def cache_groups(cores):
    """Indexes of the cores that share a last-level cache. A virtual machine
    may report one cache for many cores; groups of eight are then assumed, as
    in one chiplet of current AMD processors."""
    groups = {}
    for index, cpus in enumerate(cores):
        path = Path(f"/sys/devices/system/cpu/cpu{cpus[0]}/cache/index3/"
                    "shared_cpu_list")
        key = path.read_text().strip() if path.exists() else ""
        groups.setdefault(key, []).append(index)
    groups = list(groups.values())
    if len(groups) == 1 and len(groups[0]) > 8:
        groups = [groups[0][i:i + 8] for i in range(0, len(groups[0]), 8)]
    return groups


def cpu_order(cores):
    """CPUs one per core first, then their siblings."""
    order, level = [], 0
    while len(order) < sum(map(len, cores)):
        order += [cpus[level] for cpus in cores if len(cpus) > level]
        level += 1
    return order


def parse_cpus(text):
    cpus = set()
    for part in text.split(","):
        low, _, high = part.partition("-")
        cpus.update(range(int(low), int(high or low) + 1))
    return cpus


def threads_of(case):
    match = re.search(r"threads:(\d+)", case)
    return int(match.group(1)) if match else 1


def environment(path):
    env = dict(os.environ)
    env.pop("LD_PRELOAD", None)
    env.pop("ALLOCATOR_EXPECT_LIBRARY", None)
    if path:
        env["LD_PRELOAD"] = path
        env["ALLOCATOR_EXPECT_LIBRARY"] = path
    return env


def prefix(cpus):
    command = ["taskset", "-c", cpus]
    if shutil.which("setarch"):
        command += ["setarch", platform.machine(), "-R"]
    return command


def list_cases(bench, pattern, quick):
    result = run([str(bench), "--benchmark_list_tests"], env=environment(""))
    if result.returncode != 0:
        sys.exit(result.stderr)
    cases = [c for c in result.stdout.split() if re.search(pattern, c)]
    if quick:
        cases = [c for c in cases if c in QUICK]
    return cases


def case_command(bench, case, min_time):
    return [str(bench), f"--benchmark_filter=^{re.escape(case)}$",
            "--benchmark_format=json", f"--benchmark_min_time={min_time}"]


def parse_case(stdout, stderr, returncode):
    if returncode != 0:
        return {"error": stderr.strip().splitlines()[-1:]}
    try:
        report = json.loads(stdout)
    except json.JSONDecodeError:
        return {"error": "unreadable output"}
    entries = [b for b in report["benchmarks"] if b.get("run_type") != "aggregate"]
    if not entries:
        return {"error": "no result"}
    entry = entries[0]
    if entry.get("error_occurred"):
        return {"error": entry.get("error_message", "error")}
    metrics = {k: v for k, v in entry.items() if isinstance(v, (int, float))
               and not isinstance(v, bool)}
    if metrics.get("items_per_second"):
        metrics["ns_per_op"] = 1e9 / metrics["items_per_second"]
    metrics["provider"] = report["context"].get("allocation_provider", "")
    return metrics


PRESSURE_LINE = re.compile(
    r"wall ([\d.]+)s cpu user ([\d.]+)s sys ([\d.]+)s faults (\d+) peak (\d+) MB;"
    r".*freed: (-?\d+), 300 ms and one alloc/free later: (-?\d+)")
RATIO_LINE = re.compile(r"mean resident/live \(live above 64 MB\) ([\d.]+)")


def parse_pressure(stdout, stderr, returncode):
    summary, ratio = PRESSURE_LINE.search(stdout), RATIO_LINE.search(stdout)
    if returncode != 0 or not summary:
        return {"error": "failed"}
    keys = ["wall_s", "user_s", "sys_s", "faults", "peak_mb", "freed_mb",
            "later_mb"]
    metrics = {k: float(v) for k, v in zip(keys, summary.groups())}
    metrics["cpu_s"] = metrics["user_s"] + metrics["sys_s"]
    metrics["resident_per_live"] = float(ratio.group(1)) if ratio else None
    return metrics


THREAD_LINE = re.compile(r"alive (-?[\d.]+), after exit (-?[\d.]+), 300 ms later "
                         r"(-?[\d.]+), huge pages (-?[\d.]+)")


def parse_threads(stdout, stderr, returncode):
    found = THREAD_LINE.search(stdout)
    if returncode != 0 or not found:
        return {"error": "failed"}
    return dict(zip(("alive_mb", "exited_mb", "later_mb", "huge_mb"),
                    map(float, found.groups())))


def write_text(path):
    """Two hundred thousand lines of twelve words drawn from 200,000 distinct
    ones, the same every run."""
    import random
    import string
    rng = random.Random(1)
    vocabulary = ["".join(rng.choices(string.ascii_lowercase,
                                      k=rng.randint(3, 10)))
                  for _ in range(200_000)]
    with open(path, "w") as file:
        for _ in range(200_000):
            file.write(" ".join(rng.choices(vocabulary, k=12)) + "\n")


def perf_options():
    """perf stat with the first six PROGRAM_EVENTS this host's perf accepts, or
    nothing without perf."""
    if not shutil.which("perf"):
        return []
    events = [e for e in PROGRAM_EVENTS.values()
              if run(["perf", "stat", "-x,", "-e", e, "--", "true"]).returncode == 0]
    return ["perf", "stat", "-x,", "-e", ",".join(events[:6]), "--"]


def write_repo(path):
    """A git repository of fifteen hundred commits, each of the same two thousand
    small text files with new contents, the same every run."""
    import random
    import string
    rng = random.Random(7)
    vocabulary = ["".join(rng.choices(string.ascii_lowercase,
                                      k=rng.randint(3, 10)))
                  for _ in range(5000)]
    names = [f"d{rng.randrange(20)}/s{rng.randrange(10)}/f{i}.txt"
             for i in range(2000)]
    stream, mark, latest = [], 1, {}
    for commit in range(1500):
        for name in rng.sample(names, 30):
            data = " ".join(rng.choices(vocabulary, k=rng.randint(50, 400)))
            stream.append(f"blob\nmark :{mark}\ndata {len(data)}\n{data}\n")
            latest[name] = mark
            mark += 1
        stream.append(f"commit refs/heads/main\nmark :{mark}\n"
                      f"committer A <a@b> {1700000000 + commit * 60} +0000\n"
                      f"data 4\nc{commit % 10:02}\n")
        mark += 1
        stream.extend(f"M 100644 :{m} {n}\n" for n, m in latest.items())
        stream.append("\n")
    run(["git", "init", "-q", str(path)])
    run(["git", "-C", str(path), "fast-import", "--quiet"],
        input="".join(stream))


def write_json(path):
    """Two hundred thousand small nested records as one JSON array."""
    import json
    records = [{"id": i, "name": f"user{i}",
                "tags": [f"a{i % 17}", f"b{i % 31}", f"c{i % 7}"],
                "nested": {"x": i, "y": str(i * 3), "z": [i % 5, i % 11]}}
               for i in range(200_000)]
    with open(path, "w") as file:
        json.dump(records, file)


def write_graph(path):
    """A directed graph of three thousand nodes, each hung on one of the thirty
    before it, and a thousand more edges between near neighbours."""
    import random
    rng = random.Random(5)
    nodes = 3000
    lines = ["digraph G {"]
    lines += [f'n{i} [label="node {i}"];' for i in range(nodes)]
    lines += [f"n{rng.randrange(max(0, i - 30), i)} -> n{i};"
              for i in range(1, nodes)]
    for _ in range(nodes // 3):
        a = rng.randrange(nodes - 1)
        b = min(nodes - 1, a + rng.randrange(1, 20))
        if a != b:
            lines.append(f"n{a} -> n{b};")
    lines.append("}")
    path.write_text("\n".join(lines) + "\n")


FIXTURES = {"{text}": ("text.txt", write_text), "{json}": ("records.json", write_json),
            "{graph}": ("graph.dot", write_graph), "{repo}": ("repo", write_repo)}


def available(programs):
    """The programs whose tool is installed; the others are named on stderr."""
    chosen = []
    for title, template, *needs in programs:
        if all(shutil.which(tool) for tool in needs):
            chosen.append((title, template))
        else:
            print(f"skipping {title}: {needs[0]} is not installed",
                  file=sys.stderr)
    return chosen


def program_command(template, work, perf):
    """The program under /usr/bin/time and perf stat, its output discarded."""
    command = template.replace("{programs}", str(ROOT / "benchmarks/programs"))
    for placeholder, (name, _) in FIXTURES.items():
        command = command.replace(placeholder, str(work / name))
    command += " > /dev/null"
    return (["/usr/bin/time", "-f", "TIME %e %U %S %M %R %F %w %c"] + perf +
            ["sh", "-c", command])


def parse_program(stdout, stderr, returncode):
    found = TIME_LINE.search(stderr)
    if returncode != 0 or not found:
        return {"error": (stderr.strip().splitlines() or ["failed"])[-1][:60]}
    wall, user, system, rss, faults, major, waits, preempted = found.groups()
    metrics = {"wall_s": float(wall), "user_s": float(user),
               "sys_s": float(system), "peak_mb": int(rss) / 1024,
               "faults": int(faults), "major_faults": int(major),
               "switches": int(waits) + int(preempted)}
    for key, event in PROGRAM_EVENTS.items():
        counted = re.search(rf"^(\d+),[^,]*,{re.escape(event)}", stderr, re.M)
        if counted:
            metrics[key] = int(counted.group(1))
    if metrics.get("cycles"):
        metrics["ipc"] = metrics.get("instructions", 0) / metrics["cycles"]
    return metrics


class Job:
    """One run: a command under one allocator, pinned when it starts."""

    def __init__(self, key, name, path, threads, command, parse, raw,
                 alone=False):
        self.key, self.name, self.path, self.threads = key, name, path, threads
        self.command, self.parse, self.raw = command, parse, raw
        self.alone = alone


def schedule(phases, cores, serial, progress):
    """Run each phase's jobs, one phase after another. A single-thread job
    takes a physical core, its first CPU, beside other such jobs, at most half
    the cores of a cache group at once so that neighbours leave it some cache
    and memory bandwidth. Jobs start in the order given. A job with
    more threads takes a whole cache group, cores that share a last-level
    cache, so its threads share that cache and no other job runs there; one
    with more threads than a group gets the machine, and so does a job marked
    alone. Serial runs one job at a time, pinned to the first cores."""
    order, groups = cpu_order(cores), cache_groups(cores)
    widest = max(map(len, groups))
    for jobs in phases:
        pending, running = list(jobs), []
        free_cores, free_groups = set(range(len(cores))), list(range(len(groups)))
        while pending or running:
            while pending:
                job = pending[0]
                whole = serial or job.alone or job.threads > widest
                if whole:
                    if running:
                        break
                    taken, groups_taken = set(free_cores), list(free_groups)
                    cpus = (order if job.threads > len(cores) else
                            order[1:2] if job.threads == 1 else
                            order[:job.threads])
                elif job.threads == 1:
                    busy = [len(set(g) - free_cores) for g in groups]
                    single = [k for gi, g in enumerate(groups)
                              if busy[gi] < (len(g) + 1) // 2
                              for k in g[::2] if k in free_cores]
                    if not single:
                        break
                    taken, groups_taken = {single[0]}, []
                    free_groups = [g for g in free_groups
                                   if single[0] not in groups[g]]
                    cpus = [cores[single[0]][0]]
                else:
                    whole_free = [g for g in free_groups
                                  if set(groups[g]) <= free_cores]
                    if not whole_free:
                        break
                    g = whole_free[0]
                    taken, groups_taken = set(groups[g]), [g]
                    free_groups.remove(g)
                    cpus = [cores[k][0] for k in groups[g][:job.threads]]
                pending.pop(0)
                free_cores -= taken
                free_groups = [g for g in free_groups if g not in groups_taken]
                out = open(job.raw, "w")
                process = subprocess.Popen(
                    prefix(",".join(map(str, cpus))) + job.command,
                    env=environment(job.path), stdout=out,
                    stderr=subprocess.PIPE, text=True)
                running.append((job, process, taken, out))
            time.sleep(0.005)
            for entry in list(running):
                job, process, taken, out = entry
                if process.poll() is None:
                    continue
                running.remove(entry)
                free_cores |= taken
                free_groups = sorted(g for g in range(len(groups))
                                     if set(groups[g]) <= free_cores)
                out.close()
                stderr = process.stderr.read()
                stdout = job.raw.read_text()
                with open(job.raw, "a") as file:
                    file.write("\n--- stderr\n" + stderr)
                progress(job, job.parse(stdout, stderr, process.returncode))


def aggregate(runs):
    """The best repetition of one case, all its metrics from that one run, with
    the median time and the spread: max over best, and median over best, which
    one runaway repetition does not move."""
    good = [r for r in runs if "error" not in r]
    if not good:
        return {"error": runs[0]["error"] if runs else "not run"}
    key = "ns_per_op" if all("ns_per_op" in r for r in good) else "wall_s"
    good = [r for r in good if key in r] or good
    if key not in good[0]:
        return dict(good[0])
    good.sort(key=lambda r: r[key])
    result = {k: v for k, v in good[0].items() if isinstance(v, (int, float))}
    values = [r[key] for r in good]
    result[key + "_median"] = statistics.median(values)
    result[key + "_spread"] = values[-1] / values[0] - 1
    result[key + "_noise"] = result[key + "_median"] / values[0] - 1
    return result


def group_of(case):
    name = re.sub(r"<[^>]*>", "", case).split("/")
    if name[0] == "allocation":
        return "/".join(name[:2])
    if name[0] in ("fill_and_drain", "rolling") and "<" in case:
        return "containers"
    if name[0] in ("map_of_strings", "vectors_growing"):
        return "containers"
    return name[0]


def fmt(value, digits=3):
    if value is None:
        return "–"
    if value == 0:
        return "0"
    magnitude = abs(value)
    if magnitude >= 1000:
        return f"{value:,.0f}"
    return f"{value:.{max(0, digits - len(str(int(magnitude))))}f}" \
        if magnitude >= 1 else f"{value:.{digits}g}"


def rel(value, base):
    """value relative to nalloc's base: nalloc is 1, absolute without one."""
    if value is None:
        return "–"
    if base is None:
        return fmt(value)
    if base == 0:
        return "1.00" if value == 0 else "–"
    ratio = value / base
    return fmt(ratio) if ratio >= 1 or ratio < 0.001 else f"{ratio:.3f}"


def table(header, rows):
    lines = ["| " + " | ".join(header) + " |",
             "|" + "|".join("---" if i == 0 else "---:"
                            for i in range(len(header))) + "|"]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines) + "\n"


def gaps(cases, names, results, threshold):
    found = []
    others = [n for n in names if n != "nalloc"]
    for case in cases:
        ours = results[case].get("nalloc", {})
        if "ns_per_op" not in ours:
            continue
        rivals = [(results[case][n]["ns_per_op"], n) for n in others
                  if "ns_per_op" in results[case].get(n, {})]
        if not rivals:
            continue
        best, who = min(rivals)
        theirs = results[case][who]
        noise = max(threshold, ours.get("ns_per_op_noise", 0))
        ratio = ours["ns_per_op"] / best
        if ratio <= 1 + noise:
            continue
        reasons = []
        for counter in COUNTERS[:1] + COUNTERS[2:]:
            a, b = ours.get(counter), theirs.get(counter)
            if a is None or b is None:
                continue
            if a - b > MEANINGFUL[counter] and a > b * 1.1:
                reasons.append(f"{counter} {fmt(a)} vs {fmt(b)}")
        found.append((ratio, case, who, ours, theirs, reasons))
    return sorted(found, reverse=True)


def programs_by(programs, names):
    """Every allocator's result of every program."""
    return [by_name.get(n, {}) for by_name in programs.values() for n in names]


def report(out, meta, names, cases, results, pressure, thread_memory,
           programs, threshold):
    lines = [f"# nalloc bench — {meta['date']}\n",
             f"nalloc commit `{meta['commit']}`{' (dirty)' if meta['dirty'] else ''}"
             f", {meta['cpu']}, kernel {meta['kernel']}, CPUs {meta['cpus']}. "
             f"{meta['repetitions']} repetitions, minimum time {meta['min_time']} "
             "per case; every case in a fresh process per allocator, pinned, "
             f"{'one at a time' if meta.get('serial') else 'side by side'}, "
             "address randomization off, allocator order rotated. Every number "
             "comes from the best repetition; time is per operation across all "
             "threads; counters are per operation, user mode, summed over "
             "threads. Outside the gap list every number is relative to "
             "nalloc's for the same row and measure: nalloc is 1, 2 is twice "
             "nalloc's value (twice the time, the misses or the memory; for "
             "scaling, twice the throughput). results.csv and results.json "
             "hold the absolute values.\n"]
    lines.append("## Allocators\n")
    lines.append(table(["name", "library", "package", "sha256"],
                       [[n, f"`{meta['allocators'][n]['path'] or 'system'}`",
                         meta['allocators'][n]['package'] or "–",
                         meta['allocators'][n]['sha256'][:12] or "–"]
                        for n in names]))

    fastest = {n: 0 for n in names}
    timed = 0
    for case in cases:
        times = [(results[case][n]["ns_per_op"], n) for n in names
                 if "ns_per_op" in results[case].get(n, {})]
        if times:
            fastest[min(times)[1]] += 1
            timed += 1
    lines.append("## Summary\n")
    lines.append(f"Fastest in {timed} cases: " + ", ".join(
        f"{n} {fastest[n]}" for n in names) + ".\n")

    found = gaps(cases, names, results, threshold)
    lines.append(f"## Gaps: {len(found)} cases where another allocator is faster\n")
    lines.append("nalloc's best repetition slower than the best other's by more "
                 f"than {threshold:.0%} and more than nalloc's median is above "
                 "its best. Counters "
                 "listed are those where nalloc spends noticeably more per "
                 "operation.\n")
    lines.append(table(
        ["case", "nalloc ns", "best", "their ns", "ratio", "cycles",
         "instructions", "branch misses", "where nalloc spends more"],
        [[f"`{case}`", fmt(ours["ns_per_op"]), who, fmt(theirs["ns_per_op"]),
          f"{ratio:.2f}",
          f"{fmt(ours.get('cycles'))} / {fmt(theirs.get('cycles'))}",
          f"{fmt(ours.get('instructions'))} / {fmt(theirs.get('instructions'))}",
          f"{fmt(ours.get('branch_misses'))} / {fmt(theirs.get('branch_misses'))}",
          "; ".join(reasons) or "no counter stands out (layout, waiting or "
          "kernel time)"]
         for ratio, case, who, ours, theirs, reasons in found]))

    groups = {}
    for case in cases:
        groups.setdefault(group_of(case), []).append(case)
    lines.append("## Results\n")
    for group, members in groups.items():
        lines.append(f"### {group}\n")
        if group == "latency":
            rows = []
            ours = results[members[0]].get("nalloc", {})
            for n in names:
                r = results[members[0]].get(n, {})
                rows.append([n] + [rel(r.get(k), ours.get(k)) for op in
                                   ("malloc", "free") for q in
                                   ("p50", "p99", "p999", "p9999", "max")
                                   for k in [f"{op}_{q}_ns"]])
            lines.append(table(["allocator"] + [f"{op} {q}" for op in
                                                ("malloc", "free") for q in
                                                ("p50", "p99", "p99.9",
                                                 "p99.99", "max")], rows))
            timer = [results[members[0]].get(n, {}).get("timer_ns") for n in names]
            timer = max((t for t in timer if t), default=0)
            lines.append(f"Time per call, including about {fmt(timer)} ns of "
                         "the timer itself.\n")
            continue
        rows = []
        for case in members:
            times = {n: results[case].get(n, {}).get("ns_per_op") for n in names}
            best = min((t for t in times.values() if t), default=None)
            ours = times.get("nalloc")
            rows.append([f"`{case}`"] + [
                ("**" + rel(t, ours) + "**" if t == best else rel(t, ours))
                if t else
                "error" if "error" in results[case].get(n, {}) else "–"
                for n, t in times.items()])
        lines.append("Time per operation:\n")
        lines.append(table(["case"] + names, rows))
        for title, keys in (("cycles / instructions / branch misses",
                             ("cycles", "instructions", "branch_misses")),
                            ("L1d / L2 / dTLB misses / minor faults",
                             ("l1d_misses", "l2_misses", "dtlb_misses",
                              "minor_faults")),
                            ("resident MB at the end / peak",
                             ("rss_mb", "peak_rss_mb"))):
            rows = [[f"`{case}`"] + [" / ".join(
                rel(results[case].get(n, {}).get(k),
                    results[case].get("nalloc", {}).get(k)) for k in keys)
                for n in names] for case in members]
            lines.append(f"{title} per operation:\n" if "MB" not in title
                         else f"{title}:\n")
            lines.append(table(["case"] + names, rows))

    scaling = {}
    for case in cases:
        if threads_of(case) > 1 or "threads:1" in case:
            family = re.sub(r"threads:\d+", "threads:N", case)
            scaling.setdefault(family, {})[threads_of(case)] = case
    scaling = {f: c for f, c in scaling.items() if len(c) > 2}
    if scaling:
        lines.append("## Scaling\n")
        lines.append("Operations per second over all threads; the host has "
                     f"{meta['cpu_count']} CPUs.\n")
        for family, by_threads in scaling.items():
            counts = sorted(by_threads)
            rate = {(n, t): 1e3 / results[by_threads[t]][n]["ns_per_op"]
                    for n in names for t in counts
                    if "ns_per_op" in results[by_threads[t]].get(n, {})}
            rows = [[n] + [rel(rate.get((n, t)), rate.get(("nalloc", t)))
                           for t in counts] for n in names]
            lines.append(f"`{family}`:\n")
            lines.append(table(["allocator"] + [str(t) for t in counts], rows))

    if pressure:
        lines.append("## Allocation pressure\n")
        lines.append("`pressure_probe`: wall and CPU time, faults, mean "
                     "resident/live, peak, and MB above the start after "
                     "everything is freed and 300 ms plus one allocation "
                     "later.\n")
        rows = []
        for (threads, arguments), by_name in pressure.items():
            ours = by_name.get("nalloc", {})
            for n in names:
                r = by_name.get(n, {})
                rows.append([f"{threads}", n] + (
                    [r.get("error", "error")] + ["–"] * 7 if "error" in r else
                    [rel(r.get(k), ours.get(k)) for k in
                     ("wall_s", "cpu_s", "faults", "resident_per_live",
                      "peak_mb", "freed_mb", "later_mb")] +
                    [f"{r.get('wall_s_spread', 0):.0%}"]))
        lines.append(table(["threads", "allocator", "wall", "cpu", "faults",
                            "resident/live", "peak", "freed", "later",
                            "spread"], rows))

    if thread_memory:
        lines.append("## Thread memory\n")
        lines.append("`thread_probe`: threads that each allocate and free "
                     "batches of objects in five small sizes, then exit; MB "
                     "above the start while they are alive, after they exit "
                     "and 300 ms plus two large allocations later, and the "
                     "huge pages held then.\n")
        rows = [[f"{threads}", f"{batch}", n] + (
            [r.get("error", "error")] + ["–"] * 3 if "error" in r else
            [rel(r.get(k), by_name.get("nalloc", {}).get(k)) for k in
             ("alive_mb", "exited_mb", "later_mb", "huge_mb")])
            for (threads, batch), by_name in thread_memory.items()
            for n in names for r in [by_name.get(n, {})]]
        lines.append(table(["threads", "batch", "allocator", "alive",
                            "exited", "later", "huge pages"], rows))

    if programs:
        lines.append("## Programs\n")
        lines.append("Real programs under each allocator by LD_PRELOAD, their "
                     "output discarded: wall seconds of the best repetition, "
                     "then that run's times, user-mode counters, faults and "
                     "peak resident memory.\n")
        walls = []
        for title, by_name in programs.items():
            times = {n: by_name.get(n, {}).get("wall_s") for n in names}
            best = min((t for t in times.values() if t), default=None)
            ours = times.get("nalloc")
            walls.append([title] + [
                ("**" + rel(t, ours) + "**" if t == best else rel(t, ours))
                if t else
                by_name.get(n, {}).get("error", "–") for n, t in times.items()])
        lines.append("Wall time:\n")
        lines.append(table(["program"] + names, walls))
        for columns in (
                [("user", "user_s"), ("system", "sys_s")],
                [("cycles", "cycles"), ("instructions", "instructions")],
                [("instructions per cycle", "ipc")],
                [("branch misses", "branch_misses"), ("L1d misses", "l1d_misses"),
                 ("L2 misses", "l2_misses"), ("dTLB misses", "dtlb_misses"),
                 ("DRAM fills", "dram_fills")],
                [("minor faults", "faults"), ("major faults", "major_faults"),
                 ("context switches", "switches"),
                 ("peak resident memory", "peak_mb")]):
            columns = [c for c in columns if any(
                c[1] in r for r in programs_by(programs, names))]
            if not columns:
                continue
            rows = [[t] + [" / ".join(
                rel(by_name.get(n, {}).get(k), by_name.get("nalloc", {}).get(k))
                for _, k in columns) for n in names]
                for t, by_name in programs.items()]
            label = " / ".join(c[0] for c in columns)
            lines.append(f"{label[0].upper() + label[1:]}:\n")
            lines.append(table(["program"] + names, rows))

    noisy = [(results[c][n]["ns_per_op_spread"], c, n) for c in cases
             for n in names if results[c].get(n, {}).get("ns_per_op_spread", 0) > 0.1]
    if noisy:
        lines.append("## Noisy cases\n")
        lines.append("Best and worst repetition more than 10% apart:\n")
        lines.append(table(["case", "allocator", "spread"],
                           [[f"`{c}`", n, f"{s:.0%}"] for s, c, n in
                            sorted(noisy, reverse=True)]))
    errors = [(c, n, results[c][n]["error"]) for c in cases for n in names
              if "error" in results[c].get(n, {})]
    if errors:
        lines.append("## Failures\n")
        lines.append(table(["case", "allocator", "error"],
                           [[f"`{c}`", n, str(e)] for c, n, e in errors]))
    (out / "report.md").write_text("\n".join(lines))


def main():
    args = parse_args()
    bench = args.build / "nalloc_bench"
    if not bench.exists():
        sys.exit(f"missing {bench}: cmake --preset benchmark && "
                 "cmake --build --preset benchmark")
    chosen = allocators(args, bench)
    names = [n for n, _ in chosen]
    allowed = parse_cpus(args.cpus) if args.cpus else os.sched_getaffinity(0)
    cores = cpu_cores(allowed)
    commit = git("rev-parse", "--short", "HEAD")
    now = datetime.datetime.now()
    out = args.out or ROOT / "build/reports" / f"{now:%Y-%m-%d-%H%M}-{commit}"
    (out / "raw").mkdir(parents=True, exist_ok=True)
    cpu = next((line.split(":", 1)[1].strip() for line in
                Path("/proc/cpuinfo").read_text().splitlines()
                if line.startswith("model name")), platform.processor())
    meta = {"date": f"{now:%Y-%m-%d %H:%M}", "commit": commit,
            "dirty": bool(git("status", "--porcelain", "--untracked-files=no")),
            "cpu": cpu, "cpu_count": len(allowed), "kernel": platform.release(),
            "cpus": ",".join(map(str, sorted(allowed))),
            "repetitions": args.repetitions, "min_time": args.min_time,
            "serial": args.serial,
            "allocators": {n: {"path": p, **describe(p)} for n, p in chosen}}
    cases = list_cases(bench, args.filter, args.quick)
    pressure_runs = [] if args.no_pressure or args.filter else (
        PRESSURE_QUICK if args.quick else PRESSURE)
    runs = {c: {n: [] for n in names} for c in cases}
    pressure_raw = {p: {n: [] for n in names} for p in pressure_runs}
    thread_runs = [] if args.no_pressure or args.filter else (
        THREAD_RUNS_QUICK if args.quick else THREAD_RUNS)
    thread_raw = {r: {n: [] for n in names} for r in thread_runs}
    rows, fits, alone, heavy, solo = [], [], [], [], []
    for index, case in enumerate(cases):
        for repetition in range(args.repetitions):
            shift = (repetition + index) % len(chosen)
            full, quick = next((v for k, v in MIN_TIME.items() if re.search(k, case)),
                               (args.min_time, args.min_time))
            for name, path in chosen[shift:] + chosen[:shift]:
                raw = out / "raw" / f"{name}-{repetition}-{re.sub(r'[^\w.-]', '_', case)}.txt"
                job = Job(("case", case, repetition), name, path, threads_of(case),
                          case_command(bench, case, quick if args.quick else full),
                          parse_case, raw)
                if re.search(SOLO, case):
                    job.alone = True
                    solo.append(job)
                else:
                    (fits if job.threads == 1 else alone).append(job)
    for threads, arguments in pressure_runs:
        for name, path in chosen:
            raw = out / "raw" / f"{name}-pressure-{threads}.txt"
            heavy.append(Job(("pressure", (threads, arguments), 0), name, path,
                             threads, [str(args.build / "pressure_probe"),
                                       *arguments.split()], parse_pressure, raw))
    for threads, batch in thread_runs:
        for name, path in chosen:
            raw = out / "raw" / f"{name}-threads-{threads}-{batch}.txt"
            heavy.append(Job(("threads", (threads, batch), 0), name, path,
                             threads, [str(args.build / "thread_probe"),
                                       str(threads), str(batch)],
                             parse_threads, raw, alone=True))
    program_runs = [] if args.filter else available(PROGRAMS)
    work = out / "programs"
    if program_runs:
        work.mkdir(exist_ok=True)
        for placeholder, (name, write) in FIXTURES.items():
            if any(placeholder in template for _, template in program_runs):
                write(work / name)
    program_raw = {t: {n: [] for n in names} for t, _ in program_runs}
    perf = perf_options() if program_runs else []
    programs_jobs = []
    for repetition in range(args.repetitions):
        for title, template in program_runs:
            for name, path in chosen:
                raw = out / "raw" / f"{name}-{re.sub(r'[^\w.-]', '_', title)}-{repetition}.txt"
                programs_jobs.append(Job(("program", title, repetition), name,
                                         path, 1,
                                         program_command(template, work, perf),
                                         parse_program, raw, alone=True))
    total = (len(fits) + len(alone) + len(heavy) + len(solo) +
             len(programs_jobs))
    print(f"{len(cases)} cases, {len(pressure_runs)} pressure runs and "
          f"{len(program_runs)} programs, "
          f"{len(chosen)} allocators, {args.repetitions} repetitions: "
          f"{total} runs {'one at a time' if args.serial else 'side by side'} "
          f"-> {out}", file=sys.stderr)
    start, done = time.monotonic(), [0]

    def progress(job, metrics):
        kind, key, repetition = job.key
        if kind == "case":
            if "provider" in metrics and job.path and \
                    Path(metrics["provider"]).resolve() != Path(job.path).resolve():
                metrics = {"error": f"served by {metrics['provider']}"}
            runs[key][job.name].append(metrics)
        elif kind == "program":
            program_raw[key][job.name].append(metrics)
            key = f"program/{key}"
        elif kind == "threads":
            thread_raw[key][job.name].append(metrics)
            key = f"threads/{key[0]}/{key[1]}"
        else:
            pressure_raw[key][job.name].append(metrics)
            key = f"pressure/{key[0]}"
        rows.append({"case": key, "allocator": job.name,
                     "repetition": repetition, **metrics})
        done[0] += 1
        print(f"\r{done[0]}/{total} {time.monotonic() - start:5.0f}s "
              f"{key[:56]:<56}", end="", file=sys.stderr, flush=True)

    schedule([fits, alone, heavy, solo, programs_jobs], cores, args.serial,
             progress)
    print(file=sys.stderr)

    results = {c: {n: aggregate(runs[c][n]) for n in names} for c in cases}
    pressure = {p: {n: aggregate(pressure_raw[p][n]) for n in names}
                for p in pressure_runs}
    programs = {t: {n: aggregate(program_raw[t][n]) for n in names}
                for t, _ in program_runs}
    thread_memory = {r: {n: aggregate(thread_raw[r][n]) for n in names}
                     for r in thread_runs}
    keys = sorted({k for r in rows for k in r} - {"case", "allocator", "repetition"})
    with open(out / "results.csv", "w", newline="") as file:
        writer = csv.DictWriter(file, ["case", "allocator", "repetition"] + keys)
        writer.writeheader()
        writer.writerows(rows)
    (out / "results.json").write_text(json.dumps(
        {"meta": meta, "cases": results,
         "pressure": {f"{t}: {a}": v for (t, a), v in pressure.items()},
         "threads": {f"{t} {b}": v for (t, b), v in thread_memory.items()},
         "programs": programs},
        indent=1))
    report(out, meta, names, cases, results, pressure, thread_memory, programs,
           args.threshold)
    subprocess.run([sys.executable, str(ROOT / "benchmarks" / "htmlreport.py"),
                    str(out)], check=True, stdout=subprocess.DEVNULL)
    print(out / "report.md")
    print(out / "report.html")


if __name__ == "__main__":
    main()
