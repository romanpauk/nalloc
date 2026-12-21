#
# This file is part of nalloc project <https://github.com/romanpauk/nalloc>
#
# See LICENSE for license and copyright information
# SPDX-License-Identifier: MIT
#

"""nalloc's benchmarks for nbench: nalloc_bench, pressure_probe,
thread_probe, floor_probe and real programs under several allocators, selected by
LD_PRELOAD and checked by the benchmark itself. See docs/benchmarks.md.

    nbench run                                   every case, default allocators
    nbench run --quick                           one case of each kind
    nbench run -v nalloc=build/x/libnalloc.so -v base=git:master
    nbench ab -v old=build/old/libnalloc.so -v new=build/nano-benchmark/libnalloc.so \\
        -c 'map_of_strings/1024;handoff/176/threads:2' -r 5
"""

import json
import os
import random
import re
import string
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from nbench import (Command, Config, Metric, Native, Programs, Variant, cmake,
                    same_file)

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("NALLOC_BUILD", ROOT / "build/nano-benchmark"))
SEARCH = ["/lib64", "/usr/lib64", "/usr/lib/x86_64-linux-gnu",
          "/usr/lib/aarch64-linux-gnu", "/usr/local/lib", "/usr/lib"]
# Allocators used when none are given: the copy the benchmark build made
# (allocators/NAME/lib/FILE), else the system's.
DEFAULTS = [("jemalloc", "libjemalloc.so", "libjemalloc.so.2"),
            ("mimalloc", "libmimalloc.so", "libmimalloc.so.2"),
            ("gperftools", None, "libtcmalloc_minimal.so.4")]


def allocator(name, path):
    """-v NAME=PATH: the library preloaded, a build directory holding
    libnalloc.so, or empty for the system allocator."""
    if path and not re.search(r"\.so(\.\d+)*$", path):
        path = f"{path}/libnalloc.so"
    if path and "{" not in path:
        path = str(Path(path).resolve())

    def verify(context, variant):
        provider = context.get("allocation_provider", "")
        if not path or same_file(provider, variant.resolve(path)):
            return None
        return f"served by {provider}"

    # preloading a library that does not replace malloc makes the benchmark
    # refuse to list its cases
    return Variant(name, artifact=path or None, verify=verify,
                   env={"LD_PRELOAD": path or None,
                        "ALLOCATOR_EXPECT_LIBRARY": path or None},
                   requires="{bench} --list > /dev/null")


def default_allocators(run):
    chosen = [allocator("nalloc", str(BUILD)), allocator("glibc", "")]
    for name, built, system in DEFAULTS:
        path = BUILD / "allocators" / name / "lib" / (built or "-")
        if not path.exists():
            path = next((Path(d) / system for d in SEARCH
                         if (Path(d) / system).exists()), None)
        if path:
            chosen.append(allocator(name, str(path)))
    return chosen


def allocation_params(name):
    """allocation/local/16/64/threads:4: the pattern, size, batch and
    alignment; rolling/16: the rolling replacement of a size."""
    parts = [p for p in name.split("/") if ":" not in p]
    pattern, numbers = ((parts[0], parts[1:]) if parts[0] == "rolling"
                        else (parts[1], parts[2:]))
    return {"pattern": pattern,
            **dict(zip(("size", "batch", "alignment"), numbers))}


def thread_params(name):
    """handoff/176/threads:2, false_sharing/scratch/threads:4: the workload,
    and its size or form."""
    parts = [p for p in name.split("/") if ":" not in p]
    found = {"workload": parts[0]}
    if len(parts) > 1:
        found["size" if parts[1].isdigit() else "form"] = parts[1]
    return found


# --quick: one case of each kind.
QUICK = [
    "allocation/local/16/64/threads:1", "allocation/local/16/64/threads:4",
    "allocation/local/176/64", "allocation/local/8192/64",
    "allocation/local/2176/64/threads:1", "allocation/local/65537/16/threads:1",
    "allocation/local/1000000/16", "allocation/local/4000000/1",
    "allocation/touched/176/64/threads:1", "allocation/phase/0/64",
    "allocation/resize/2177/64", "allocation/calloc/4096/64",
    "allocation/aligned/64/64/64", "rolling/16/threads:1",
    "rolling/0/threads:1", "rolling/0/threads:4", "handoff/176/threads:2",
    "producer_consumer/threads:4", "larson/threads:4", "thread_churn/threads:4",
    "false_sharing/scratch/threads:4",
    "fill_and_drain<set_t>/1024", "rolling<unordered_t>/1024",
    "map_of_strings/1024", "latency",
]
# Single-thread cases bound by memory, and latency, run alone.
SOLO = (r"^(fill_and_drain|rolling|map_of_strings)\b.*/(65536|131072)$"
        r"|^latency$")
MIN_TIME = {r"^latency$": ("2s", "0.5s"),
            r"^rolling/0/threads:(32|64)$": ("1s", "1s")}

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
    if ratio:
        metrics["resident_per_live"] = float(ratio.group(1))
    return metrics


THREAD_LINE = re.compile(r"alive (-?[\d.]+), after exit (-?[\d.]+), 300 ms "
                         r"later (-?[\d.]+), huge pages (-?[\d.]+)")


def parse_threads(stdout, stderr, returncode):
    found = THREAD_LINE.search(stdout)
    if returncode != 0 or not found:
        return {"error": "failed"}
    return dict(zip(("alive_mb", "exited_mb", "later_mb", "huge_mb"),
                    map(float, found.groups())))


FLOOR_LINE = re.compile(r"alive (-?[\d.]+), settled (-?[\d.]+), exited "
                        r"(-?[\d.]+), later (-?[\d.]+)")


def parse_floor(stdout, stderr, returncode):
    found = FLOOR_LINE.search(stdout)
    if returncode != 0 or not found:
        return {"error": "failed"}
    return dict(zip(("alive_kb", "settled_kb", "exited_kb", "later_kb"),
                    map(float, found.groups())))


def write_text(path):
    """Two hundred thousand lines of twelve words drawn from 200,000 distinct
    ones, the same every run."""
    rng = random.Random(1)
    vocabulary = ["".join(rng.choices(string.ascii_lowercase,
                                      k=rng.randint(3, 10)))
                  for _ in range(200_000)]
    with open(path, "w") as file:
        for _ in range(200_000):
            file.write(" ".join(rng.choices(vocabulary, k=12)) + "\n")


def write_repo(path):
    """A git repository of fifteen hundred commits, the same every run."""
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
    subprocess.run(["git", "init", "-q", str(path)], check=True)
    subprocess.run(["git", "-C", str(path), "fast-import", "--quiet"],
                   input="".join(stream), text=True, check=True)


def write_json(path):
    records = [{"id": i, "name": f"user{i}",
                "tags": [f"a{i % 17}", f"b{i % 31}", f"c{i % 7}"],
                "nested": {"x": i, "y": str(i * 3), "z": [i % 5, i % 11]}}
               for i in range(200_000)]
    with open(path, "w") as file:
        json.dump(records, file)


def write_graph(path):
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
    Path(path).write_text("\n".join(lines) + "\n")


def write_bat_input(path):
    source = (ROOT / "benchmarks/programs/compile.cc").read_bytes()
    path.write_bytes((source + b"\n") * 900)


def write_cargo_workspace(path):
    with TemporaryDirectory(dir=path.parent) as directory:
        workspace = Path(directory) / path.name
        workspace.mkdir()
        (workspace / "Cargo.toml").write_text(
            '[workspace]\nresolver = "2"\nmembers = ["package-*"]\n')
        for i in range(240):
            package = workspace / f"package-{i:03d}"
            (package / "src").mkdir(parents=True)
            (package / "src/lib.rs").write_text(f"pub fn id() -> u32 {{ {i} }}\n")
            dependencies = sorted({j for j in (i - 1, i - 5, i // 2, i // 5)
                                   if 0 <= j < i})
            (package / "Cargo.toml").write_text(
                f'[package]\nname = "package_{i:03d}"\nversion = "0.1.0"\n'
                'edition = "2021"\n\n[dependencies]\n'
                + "".join(f'package_{j:03d} = {{ path = "../package-{j:03d}" }}\n'
                          for j in dependencies))
        subprocess.run(["cargo", "generate-lockfile", "--offline"], cwd=workspace,
                       env={**os.environ, "CARGO_HOME": str(workspace / ".cargo-home")},
                       check=True)
        workspace.rename(path)


def build_rust_churn(path):
    source = ROOT / "benchmarks/programs/rust_churn.rs"
    with TemporaryDirectory(dir=path.parent) as directory:
        binary = Path(directory) / path.name
        subprocess.run(["rustc", "--edition=2021", "-O", str(source), "-o", str(binary)],
                       check=True)
        binary.rename(path)


P = "{programs}"
PROGRAMS = {
    "clang++ -O2": f"clang++ -std=c++20 -O2 -c {P}/compile.cc -o /dev/null",
    "g++ -O2": f"g++ -std=c++20 -O2 -c {P}/compile.cc -o /dev/null",
    "clang++ -O2, templates":
        f"clang++ -std=c++20 -O2 -c {P}/templates.cc -o /dev/null",
    "g++ -O2, templates":
        f"g++ -std=c++20 -O2 -c {P}/templates.cc -o /dev/null",
    "bat syntax highlighting":
        ('bat --no-config --color=always --paging=never --style=plain '
         '--wrap=never --language=cpp "{bat_input}"', "bat"),
    "cargo metadata":
        ('CARGO_HOME="{cargo_workspace}/.cargo-home" cargo metadata --offline '
         '--locked --format-version 1 --manifest-path "{cargo_workspace}/Cargo.toml"',
         "cargo", "rustc"),
    "rustc -O":
        (f'rustc --edition=2021 -O --crate-type=lib --emit=obj "{P}/compile.rs" '
         '--out-dir "{rust_output}"', "rustc"),
    "rust collection churn": ('"{rust_churn}"', "rustc"),
    "python": f"python3 {P}/objects.py",
    "python, PYTHONMALLOC=malloc": f"PYTHONMALLOC=malloc python3 {P}/objects.py",
    "gawk word count":
        "gawk '{for (i = 1; i <= NF; i++) c[$i]++} END {print length(c)}' {text}",
    "perl word count":
        "perl -ne 'for (split) {$c{$_}++} END {print scalar keys %c}' {text}",
    "sort and count words, piped":
        "tr -s ' ' '\\n' < {text} | sort -S 1G | uniq -c | sort -rn | head -3",
    "xz round trip": "xz -1 -T1 -c {text} | xz -d | wc -c",
    "perl, nested data": (f"perl {P}/nested.pl", "perl"),
    "python, JSON": (f"python3 {P}/json_objects.py", "python3"),
    "python, JSON, PYTHONMALLOC=malloc":
        (f"PYTHONMALLOC=malloc python3 {P}/json_objects.py", "python3"),
    "lua": (f"lua {P}/objects.lua", "lua"),
    "php, USE_ZEND_ALLOC=0": (f"USE_ZEND_ALLOC=0 php {P}/objects.php", "php"),
    "jq": ("jq -c '[.[] | select(.id % 3 == 0) | {name, n: (.tags | length), "
           "s: (.nested.y | tonumber)}] | length' {json}", "jq"),
    "graphviz dot": ("dot -Tplain {graph}", "dot"),
    "git pack-objects, 4 threads":
        ("git -C {repo} rev-list --objects --all | git -C {repo} pack-objects "
         "--stdout --threads=4 --window=50", "git"),
}

config = Config(
    name="nalloc", reports="build/reports",
    variant=allocator, default_variants=default_allocators,
    reference="nalloc", repetitions=2,
    subst={"bench": str(BUILD / "nalloc_bench"), "tools": str(BUILD),
           "programs": str(ROOT / "benchmarks/programs")},
    # git:REF and cmake:OPTIONS build libnalloc.so as the benchmark preset
    # does (Release, clang); the benchmark of the main build runs every variant
    build=[cmake(options=["-DCMAKE_C_COMPILER=clang",
                          "-DCMAKE_CXX_COMPILER=clang++", "-DBUILD_TESTING=OFF"],
                 targets=["nalloc"])],
    fixtures={"text": write_text, "json": write_json, "graph": write_graph,
              "repo": write_repo, "bat_input": write_bat_input,
              "cargo_workspace": write_cargo_workspace,
              "rust_output": Path.mkdir, "rust_churn": build_rust_churn},
    suites=[
        # one thread's patterns; an operation is an allocate/free pair
        Native("allocation", "{bench}", title="Allocation",
               include=r"^(allocation|rolling)/", params=allocation_params,
               group=lambda name: allocation_params(name)["pattern"],
               alone=SOLO, min_time=MIN_TIME, quick=QUICK,
               operation="allocate/free pair"),
        # threads that hand objects over, come and go, or share lines; an
        # operation is the workload's own (an object, a replacement, a thread)
        Native("threads", "{bench}", title="Threads",
               include=r"^(handoff|producer_consumer|larson|thread_churn|"
                       r"false_sharing)/",
               params=thread_params, min_time=MIN_TIME, quick=QUICK),
        # standard containers through operator new and delete; an operation
        # is an element
        Native("containers", "{bench}", title="Containers",
               include=r"^(fill_and_drain<|rolling<|map_of_strings/|"
                       r"vectors_growing/)",
               params=r"^(?P<workload>\w+?)(?:<(?P<container>\w+?)_t>)?/"
                      r"(?P<elements>\d+)",
               alone=SOLO, quick=QUICK, operation="element"),
        # single calls timed on their own: latency (the replacement, per
        # malloc/free pair) and its cases latency/malloc and latency/free
        Native("latency", "{bench}", title="Latency", include="^latency$",
               params=r"^latency/(?P<call>\w+)$", alone=SOLO,
               min_time=MIN_TIME, primary="p99_ns",
               description="Every malloc and free of a random replacement "
                           "among 4,096 objects of 16 B to 4 MiB, timed on "
                           "its own; the percentiles include the timer's own "
                           "cost."),
        Command("pressure", "{tools}/pressure_probe {threads} {args}",
                title="Allocation pressure",
                values=[{"threads": t, "args": "10000000 512 32 3"}
                        for t in (1, 4, 8, 16)],
                quick_values=[{"threads": 4, "args": "1000000 128 16 2"}],
                case="threads:{threads}", threads="{threads}",
                parse=parse_pressure, repetitions=1,
                description="pressure_probe: wall and CPU time, faults, mean "
                            "resident/live, peak, and MB above the start after "
                            "everything is freed and 300 ms later."),
        Command("thread_memory", "{tools}/thread_probe {threads} {batch}",
                title="Thread memory",
                values=[{"threads": 64, "batch": 16},
                        {"threads": 128, "batch": 4096}],
                quick_values=[{"threads": 128, "batch": 4096}],
                case="threads:{threads}/batch:{batch}", threads="{threads}",
                placement="alone", parse=parse_threads, primary="later_mb",
                repetitions=1),
        Command("thread_floor", "{tools}/floor_probe {threads} {sizes}",
                title="Thread floor",
                values=[{"threads": 256, "sizes": n} for n in (0, 1, 10)],
                quick_values=[{"threads": 256, "sizes": n} for n in (1, 10)],
                case="threads:{threads}/sizes:{sizes}", threads="{threads}",
                placement="alone", parse=parse_floor, primary="settled_kb",
                repetitions=1,
                description="floor_probe: resident KiB per thread above the "
                            "start while 256 threads hold one object of each "
                            "of the first `sizes` sizes, after a pause "
                            "(settled), after they exit, and 300 ms later. "
                            "Sizes 0 is the control: the thread cost that "
                            "every allocator pays."),
        Programs("programs", PROGRAMS, title="Programs",
                 params=lambda name: {"program": name}),
    ],
    metrics=[
        Metric("resident_per_live", "Resident / live", section="memory",
               noise=0.1),
        Metric("freed_mb", "After freeing", "MB", section="memory", abs_tol=1),
        Metric("later_mb", "300 ms later", "MB", section="memory", abs_tol=1),
        Metric("alive_mb", "Threads alive", "MB", section="memory", abs_tol=1),
        Metric("exited_mb", "Threads exited", "MB", section="memory",
               abs_tol=1),
        Metric("alive_kb", "Alive", "KiB per thread", section="memory",
               abs_tol=1),
        Metric("settled_kb", "Settled", "KiB per thread", section="memory",
               abs_tol=1),
        Metric("exited_kb", "Exited", "KiB per thread", section="memory",
               abs_tol=1),
        Metric("later_kb", "300 ms later", "KiB per thread", section="memory",
               abs_tol=1),
        Metric("huge_mb", "Huge pages", "MB", section="memory"),
        Metric("peak_mb", abs_tol=1),
        Metric("rss_mb", abs_tol=1),
        Metric("peak_rss_mb", abs_tol=1),
    ],
)
