# Benchmarks

`nalloc_bench` is a single executable that contains every benchmark case,
built on the [nbench](https://github.com/romanpauk/nbench) harness. The
`benchmark` preset builds it by setting `NALLOC_BUILD_BENCHMARKS=ON`.

The cases call the standard allocation functions directly, and `LD_PRELOAD`
selects the allocator under test. Every allocator therefore runs the same
executable. The harness performs no heap allocation itself, so the process
heap serves only the cases, the C++ runtime and the dynamic loader.

Before it runs or lists any case, the program resolves which library
provides `malloc`, `free`, `calloc` and `realloc`. With
`ALLOCATOR_EXPECT_LIBRARY` set, it also verifies that this is the expected
library.

The `nbench` command, configured by
[benchmarks/nbench_conf.py](../benchmarks/nbench_conf.py), runs
`nalloc_bench`, `pressure_probe`, `thread_probe`, `floor_probe` and a set of application
workloads under several allocators, and writes a report.

## Installing nbench

The `nbench` command requires Python 3.14. Install it with uv:

```sh
uv tool install git+https://github.com/romanpauk/nbench
```

Alternatively, run it without installing:

```sh
uv run --with nbench@git+https://github.com/romanpauk/nbench nbench ...
```

The build fetches the C++ harness at the commit pinned in
[CMakeLists.txt](../CMakeLists.txt). To build against a local source tree
instead, configure with `-DFETCHCONTENT_SOURCE_DIR_NBENCH=PATH`. `nbench`
looks for the executables in `build/nano-benchmark`, or in the directory
named by the `NALLOC_BUILD` environment variable.

## Running the benchmarks

```sh
cmake --preset benchmark
cmake --build --preset benchmark
nbench run
nbench run --quick
nbench run --filter 'larson|producer' \
    -v nalloc=build/other/libnalloc.so -v jemalloc=/lib64/libjemalloc.so.2
```

`nbench run` runs every case. `--quick` runs one case of each kind; the
application workloads take most of its run time. `--filter` selects cases by
a regular expression, and `-s` selects suites by a regular expression. For
example, `-s 'allocation|threads|containers|latency'` runs the cases without
the probes and the application workloads.

### Selecting the allocators

The benchmark build also builds mimalloc and jemalloc from source, with the
same compiler and their default configuration, into
`build/nano-benchmark/allocators/`.

By default, nbench compares nalloc, the glibc allocator, mimalloc, jemalloc
and, if installed, gperftools tcmalloc. If the source build of mimalloc or
jemalloc is missing, nbench uses the system copy. It skips a library that
does not interpose `malloc` when preloaded.

`-v NAME=VALUE` selects the allocators explicitly. `VALUE` is one of:

- the path of a shared library;
- a build directory that contains `libnalloc.so`;
- `git:REF`, which builds `libnalloc.so` at that commit;
- an empty path, for the system allocator.

## Comparing two builds

`nbench ab` runs selected cases under several libraries. The runs are
sequential, interleaved and pinned to CPUs, and the output is each
library's best-of-N time, cycles and instructions per operation. Use it to
evaluate a change: the host's performance drifts too much for results from
different sessions to be comparable.

```sh
nbench ab -v old=build/old/libnalloc.so \
    -v new=build/nano-benchmark/libnalloc.so \
    -c 'map_of_strings/1024;handoff/176/threads:2' -r 5
nbench ab -v base=git:master -v new=build/nano-benchmark \
    -c 'allocation/local/176/64' -r 5
```

`-c` takes case names separated by `;`, and `-r` sets the number of
repetitions. Here `build/old/libnalloc.so` stands for a copy of the library
from an earlier build. `-v NAME=git:REF` builds `libnalloc.so` at that
commit with the configuration of the `benchmark` preset (Release, Clang) and
runs it under the same `nalloc_bench`.

To compare two builds of nalloc in a full report, name the candidate
`nalloc` and the baseline any other name. The gap list then shows the cases
where the candidate is slower:

```sh
nbench run -v nalloc=build/nano-benchmark -v base=git:master
```

`nbench run --baseline latest` lists, after a run, the changes that exceed
each metric's noise since the last full run.

Build both libraries with the same flags. Code layout alone shifts the fast
paths by several cycles.

## Run scheduling

`nbench run` runs every case in a fresh process for every allocator, so that
no case inherits the heap state of another. Runs execute concurrently on
separate physical cores, with address space layout randomization (ASLR)
disabled.

All runs of one case, for every allocator and repetition, start together,
so they share the host's conditions. Their placement depends on the thread
count:

- A single-thread run occupies at most half the cores that share a
  last-level cache.
- A multi-thread run (`threads:N` in its name) occupies a whole group of
  cores that share a cache. If the system reports one cache for all cores,
  nbench assumes groups of eight.
- A run with more threads than a group has cores runs alone.

Times are a few percent higher than in sequential runs, because of
all-core clock frequencies. The effect is the same for every allocator, and
cycle and instruction counts are unaffected.

Containers of 65,536 elements and more, and `latency`, run alone, as the
application workloads do. They are memory-bound and sensitive to concurrent
load. `--serial` runs everything sequentially.

Every metric of a case comes from its best repetition. The host's
performance can drift widely between sessions, and an allocator can have an
outlier run.

## The report

`nbench run` writes its report to `build/reports/DATE-COMMIT/`.
`build/reports/latest` points to the last full run. The directory contains:

- `report.md`, the summary described below;
- `report.html`, the same results as a single browsable page;
- `results.csv`, one row per run, with absolute values;
- `results.json`, the aggregates, with absolute values;
- `raw/`, the output of every run.

`nbench report DIR` regenerates `report.md` and `report.html` from
`results.json`.

### report.md

`report.md` contains, in order:

- the allocators and the host;
- the **gap list**: every case where another allocator's best time beats
  nalloc's by more than 3%, and by more than the spread of nalloc's own runs
  (its median above its best). It is sorted by ratio, and names the counters
  where nalloc is noticeably higher per operation: instructions, branch
  misses, L1d, L2 and dTLB misses, and page faults;
- for each suite and group, the time per operation, cycles, instructions,
  branch misses, cache and TLB misses, page faults and RSS;
- scaling tables, with operations per second at each thread count;
- latency percentiles;
- the pressure and thread probes, and the application workloads;
- noisy cases, failures and skipped workloads.

nalloc's column holds absolute values. Every other value is a ratio to
nalloc's value in the same row and metric: 1.3 means 30% more time, misses
or memory, or 30% more throughput in the scaling tables. A dash (`–`) means
that nalloc's value is 0 and the other's is not.

### report.html

`report.html` shows the geometric means of every counter relative to a
selected allocator, every case with all its counters, the latency
percentiles, the probes and the application workloads. Values are shown
either as absolute numbers or relative to the selected allocator.

### explorer.html

`build/reports/explorer.html` presents every run on one page. It shows a
single run as above, compares any dimension while holding the others
fixed, and plots a metric across runs. Dimensions include the allocators,
the builds, the machine (named with `--machine`) and tags such as
`--tag governor=performance`.

Times from different sessions are comparable only relative to nalloc in
the same run, and the page provides that view. `nbench import DIR` imports
the runs of another machine.

## Counters

Every case reports these counters of its timed loop, per operation:

- user-mode instructions and cycles;
- branch misses;
- L1d read misses;
- L2 misses (the generic cache-miss event, which counts L2 demand misses on
  AMD Zen);
- dTLB read misses;
- minor page faults.

Each thread opens and reads its own counters with `perf_event_open`, and
the counts are summed over the threads. A thread that cannot open an event
omits it.
Opening the counters requires `kernel.perf_event_paranoid` to be 2 or less.

The first thread also records the RSS at the end of the case, after it has
freed everything, and the peak RSS of the process (`VmHWM`).

An operation is an allocate/free pair, unless the case defines otherwise.
Multi-thread times are wall-clock time divided by the total operations of
all threads. A lower time at a higher thread count therefore indicates
better scaling.

## Cases

The cases form four suites. Each suite is one class of workload with its own
unit of measurement:

| Suite | Workload | Unit |
|---|---|---|
| `allocation` | Single-thread allocation patterns. | Per allocate/free pair. |
| `threads` | Multi-thread workloads. | Per operation of the case. |
| `containers` | Standard containers. | Per element. |
| `latency` | Individually timed calls. | Percentiles of `latency/malloc` and `latency/free`. |

A case encodes its parameters in its name: the pattern, size, batch, thread
count, container and element count. The explorer compares and plots along
these parameters. For example, scaling is time as a function of `threads`.

### Single-thread cases

- `allocation/local/<size>/<batch>` allocates a batch of objects, then frees
  them, without accessing the payload. `allocation/small` covers the 24
  strides up to 2,048 bytes.
- `allocation/touched` does the same, and writes one byte per page and the
  last byte.
- `allocation/phase/0/64` cycles its batches through 16, 80, 176, 2048,
  2176, 8193 and 65537 bytes.
- `allocation/resize` reallocates each object, after writing to it, to twice
  its size plus one. `allocation/shrink` reallocates it to half its size.
- `allocation/calloc` uses `calloc`.
- `allocation/aligned/<size>/<batch>/<alignment>` uses aligned allocation.
- `allocation/usable` calls `malloc_usable_size` on each object.
- `rolling/<size>` replaces random objects in a live set of 256, and writes
  to each new object. Size 0 mixes sizes from 16 B to 256 KiB.
- `latency` times each `malloc` and `free` individually with the timestamp
  counter (`rdtsc` on x86-64, `cntvct_el0` on arm64), while it replaces
  random objects in a live set of 4,096 objects of 16 B to 4 MiB. It runs
  for two seconds, or half a second with `--quick`, so that pages freed
  early are released during the run. It reports p50, p99, p99.9, p99.99 and
  the maximum in nanoseconds. These include the timer overhead, which is
  reported separately.
- The container cases use `operator new` and `operator delete`.
  `std::list`, `std::set` and `std::unordered_set` of 1,024 to 131,072
  elements are filled and drained (`fill_and_drain`), or kept at a constant
  size with one erase and one insert per step (`rolling`).
  `map_of_strings` fills an `std::unordered_map` with strings longer than
  the small-string optimization buffer, and `vectors_growing` grows 64
  vectors one element at a time. An operation is one element.

### Multi-thread cases

A case with `threads:N` in its name runs N threads, with N from 1 to 64.

- `allocation/local`, `allocation/touched` and `rolling` run at
  representative sizes, each thread on its own objects. The `fill_and_drain`
  and `rolling` container cases also run with four threads, at 131,072
  elements.
- `handoff/<size>/threads:2`: two threads allocate batches of 256 objects
  and free each other's batch. The two release/acquire synchronization
  points per batch are included in the time.
- `producer_consumer/threads:N`: N−1 producer threads allocate and write
  objects of 16 B to 1 KiB, and pass them through ring buffers to one
  consumer thread that frees them all, as in xmalloc-test. An operation is
  one object.
- `larson`: each thread replaces random objects in its own array. Every
  round, the threads exit and new threads take over the arrays. Objects are
  therefore freed by threads other than the allocating thread, and exited
  threads leave memory behind.
- `thread_churn`: N threads at a time start, allocate and free 64 objects,
  leave 16 objects for the main thread to free, and exit. An operation is
  one thread, and the counters are those of the main thread only.
- `false_sharing/scratch`: each thread frees a small object that the main
  thread allocated for it. It then allocates, writes and frees an object of
  the same size in a loop. An allocator that returns the freed object or an
  adjacent one causes the threads to write to the same cache line.
  `false_sharing/thrash` does the same without the objects from the main
  thread.

These workloads are synthetic throughput and latency tests, not application
traces.

### Running a case manually

`nalloc_bench` runs individual cases without nbench:

- `--run NAME` runs one case and prints the result as JSON lines, the
  format that nbench parses.
- `--filter TEXT` runs every case whose name contains `TEXT`, in one
  process, and prints a table.

Pin the process to a CPU for stable results:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  taskset -c 2 build/nano-benchmark/nalloc_bench \
    --run allocation/local/16/64/threads:1
```

## Allocation pressure probe

`pressure_probe` runs a workload that preallocated buffers cannot serve:

```
pressure_probe threads allocations peak_mb trough_mb waves
```

- The live set oscillates between the trough and the peak.
- Sizes range from 16 B to 16 MiB: 70% up to 512 B, 25% up to 64 KiB, 4.5%
  up to 1 MiB, and 0.5% above.
- Lifetimes are random, and one free in twenty is a remote free.
- One byte is written per page of every allocation.

Every two seconds, the probe prints RSS and live memory. At the end it
prints the mean ratio of RSS to live memory, the CPU time and the page
faults. It also prints the RSS after everything is freed, 300 ms later, and
after one more large free.

CTest runs a short configuration under both the system allocator and nalloc.
nbench runs it as the `pressure` suite, at 1, 4, 8 and 16 threads, or once
at four threads with `--quick`. To run it manually:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/pressure_probe 1 10000000 512 32 3
```

Evaluate the CPU time together with the ratio of RSS to live memory. System
time here consists mostly of page faults. An allocator that releases pages
early lowers the ratio and pays for it in page faults. An allocator that
never releases pages has the opposite profile.

## Thread memory probe

`thread_probe` measures the memory footprint of many threads with small
working sets:

```
thread_probe threads batch
```

It starts all threads at once. Each thread allocates and frees batches of
`batch` objects in five small sizes, from 16 to 256 bytes, and writes every
object. After twelve rounds, each thread waits until all threads have
finished, and exits.

The probe prints the RSS above the baseline while the threads are alive,
after they exit, and 300 ms and two large allocations later. It also prints
the huge pages that the process holds at that point.

nbench runs it as the `thread_memory` suite, alone on the machine: with 64
threads and batches of 16, and with 128 threads and batches of 4096. With
`--quick`, it runs only the second configuration.

The probe detects an allocator whose footprint grows beyond what many
threads with small working sets require, or persists after the threads
exit. Two typical causes are huge pages that stay resident when memory is
released in fragments smaller than a huge page, and deep per-thread caches
retained after thread exit.

## Thread floor probe

`floor_probe` measures the resident memory that each thread costs when it
allocates a few objects and keeps them:

```
floor_probe threads sizes
```

Every thread allocates one object of each of the first `sizes` sizes, from
16, 32, 48, 64, 96, 128, 256, 512, 1024 and 4096 bytes (`sizes` is 0 to 10),
and writes every byte. It then waits until all threads hold their objects,
and until the main thread releases them. Before it records the start, the
main thread allocates, writes and frees two 20 MiB blocks, so that the pages
an allocator retains from those blocks are part of the start and not counted
against the threads. It records the RSS from `/proc/self/statm` (on FreeBSD,
from the `kern.proc.pid` sysctl) at four points, printed as KiB per thread
above the start:

- `alive`: all threads hold their objects.
- `settled`: the threads are still alive, after a 300 ms sleep and the same
  two 20 MiB allocations by the main thread. This is the
  memory that the allocator cannot return while the threads live.
- `exited`: after all threads are joined.
- `later`: after another 300 ms sleep and two more 20 MiB allocations.

`sizes` 0 is the control. Its threads allocate nothing, so it measures the
stack, thread-local storage and kernel cost that every allocator pays. The
output does not subtract it. Compare a run with the control of the same
allocator and thread count, or with the control of glibc, to get the
allocator's own cost per thread.

nbench runs it as the `thread_floor` suite, alone on the machine: 256 threads
with `sizes` 0, 1 and 10, or 1 and 10 with `--quick`. The primary metric is
`settled_kb`. To run it manually:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  taskset -c 0-7 build/nano-benchmark/floor_probe 256 1
```

## Programs

nbench also runs application workloads under each allocator, as the
`programs` suite. It preloads the allocator as for the cases, and discards
the programs' output.

| Program | Input | Exercised |
|---|---|---|
| `clang++` and `g++ -O2` | [compile.cc](../benchmarks/programs/compile.cc) | Standard headers, containers, regex and variant instantiated over several types. |
| `clang++` and `g++ -O2` | [templates.cc](../benchmarks/programs/templates.cc) | Recursive variadic templates, constexpr tables, variant visits and tuples. Dominated by the compiler's own allocations. |
| `bat` | Repeated copies of [compile.cc](../benchmarks/programs/compile.cc) | C++ syntax highlighting with color enabled. |
| `cargo metadata` | A generated workspace of 240 local packages | Loading manifests and resolving metadata from a locked workspace, offline. |
| `rustc -O` | [compile.rs](../benchmarks/programs/compile.rs) | Optimized object code for modules that instantiate Rust collections with distinct key types. |
| Rust collection churn | [rust_churn.rs](../benchmarks/programs/rust_churn.rs) | Replacing live records containing strings and byte buffers through `std::alloc::System`. |
| `python3` | [objects.py](../benchmarks/programs/objects.py) | Construction and destruction of dicts, lists and strings, a JSON round trip, and sorting. |
| `python3` | [json_objects.py](../benchmarks/programs/json_objects.py) | 300,000 JSON records constructed and round-tripped. |
| `perl` | [nested.pl](../benchmarks/programs/nested.pl) | Hashes of arrays of hashes. |
| `lua` | [objects.lua](../benchmarks/programs/objects.lua) | Nested records. |
| `php` with `USE_ZEND_ALLOC=0` | [objects.php](../benchmarks/programs/objects.php) | Nested records. |
| `gawk` and `perl` | Generated text | Counting the occurrences of each word. |
| `tr`, `sort -S 1G`, `uniq` | Generated text | Splitting the text into lines, then sorting, counting and ranking them: over a hundred MB of lines. |
| `xz -1` | Generated text | A compression and decompression round trip. |
| `jq` | A generated JSON array of 200,000 records | Filtering the records. |
| Graphviz `dot` | A generated graph of 3,000 nodes | Graph layout. |
| `git pack-objects` | A generated repository of 1,500 commits | Packing the objects with four threads. |

The generated text has 2.4 million words drawn from a vocabulary of 200,000
distinct words. nbench generates the inputs once per run.

Each Python workload runs twice: once with Python's small-object allocator
(pymalloc), and once with `PYTHONMALLOC=malloc`. PHP runs with
`USE_ZEND_ALLOC=0`. With these settings, every object allocation goes
through the allocator under test.

A program that is not installed is skipped. For the Rust programs, use tools
built with the system allocator so that `LD_PRELOAD` can select the allocator.
The churn executable is compiled once before measurement. The programs run
sequentially, alone on the machine, because a memory-bound program is
sensitive to concurrent load.

Each program runs under `/usr/bin/time` and, if available, `perf stat`. The
report gives the wall-clock time of the best repetition and, for that run:

- user and system time;
- cycles, instructions and instructions per cycle;
- L2, dTLB and branch misses, and DRAM demand fills, in user mode;
- minor and major page faults;
- context switches;
- peak RSS.

The six hardware events fit in the core's counters, so none of them is
multiplexed. Where perf does not support the DRAM event, L1d misses replace
it.

## Footprint probe

`malloc_probe` measures the RSS that a simple allocation pattern leaves
behind. It calls the standard `malloc` and `free`, so `LD_PRELOAD` selects
the allocator.

The probe runs two cycles. Each cycle allocates 8,192 objects of 2,048
bytes, writes to them and frees them. It then allocates, writes and frees
one object of 16 MiB.

After each stage, the probe reports:

- the live requested bytes;
- the minor page faults of the stage, and the major page faults so far;
- the current RSS and `AnonHugePages` of the process, from
  `/proc/self/smaps_rollup`; on FreeBSD, the RSS from the `kern.proc.pid`
  sysctl, and `AnonHugePages` as 0;
- the peak RSS reported by the kernel through `getrusage`.

The probe performs no heap allocation while it reports. It uses a fixed
buffer on the stack and reads files with system calls. It writes to its own
pointer array before it measures the baseline.

The RSS includes the executable, the shared libraries, the allocator's
metadata and the payload. Compare the stages by current RSS, not by the
peak. The probe calls no allocator-specific function to collect, trim or
report statistics.

`malloc_probe --sparse` tests reuse across size classes. It allocates and
writes 65,536 objects of 80 bytes, and frees all but every 256th one. It
then allocates and writes 65,536 objects of 256 bytes. Finally it frees
those objects, verifies the contents of the surviving 80-byte objects, and
frees them too. The first cycle measures cold reuse across size classes,
and the second warm reuse.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_probe --sparse
```

## Duplicate check

[experiments/duplicates.c](../experiments/duplicates.c) verifies that an
allocator never returns memory that overlaps a live allocation. It writes a
random ID into every live object, and verifies the ID after the allocation
and again before each free. The CMake build does not build it. Compile it
manually and run it under any preload library:

```sh
cc -O2 -o build/duplicates experiments/duplicates.c
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" \
  build/duplicates COUNT MODE SIZE ROUNDS
```

`MODE` sets the free order: 0 sequential, 1 shuffled, 2 reversed, and 3
shuffled with varying sizes. The program prints `ok` when every check
passes. For example, this loop covers several sizes in every mode:

```sh
for size in 16 24 48 64 100 176 256 512 1000; do
  for mode in 0 1 2 3; do
    LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" \
      build/duplicates 200000 $mode $size 6
  done
done
```
