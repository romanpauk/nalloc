# Benchmarks

`nalloc_bench` is one program that contains every benchmark case, built on
the [nbench](https://github.com/romanpauk/nbench) harness. The `benchmark`
preset builds it by setting `NALLOC_BUILD_BENCHMARKS=ON`.

The cases call the standard allocation functions directly, and `LD_PRELOAD`
chooses the allocator under test. Every allocator therefore runs the same
executable. The harness allocates nothing itself, so the process heap serves
only the cases, the C++ runtime and the loader.

Before it runs or lists any case, the program checks which library provides
`malloc`, `free`, `calloc` and `realloc`. With `ALLOCATOR_EXPECT_LIBRARY` set,
it also checks that this is the expected library.

The `nbench` command, configured by
[benchmarks/nbench_conf.py](../benchmarks/nbench_conf.py), runs
`nalloc_bench`, `pressure_probe`, `thread_probe` and a set of real programs
under several allocators, and writes a report.

## Installing nbench

The `nbench` command needs Python 3.14. Install it with uv:

```sh
uv tool install git+https://github.com/romanpauk/nbench
```

Or run it without installing:

```sh
uv run --with nbench@git+https://github.com/romanpauk/nbench nbench ...
```

The build fetches the C++ harness at the commit that
[CMakeLists.txt](../CMakeLists.txt) names. To build against a local checkout
instead, configure with `-DFETCHCONTENT_SOURCE_DIR_NBENCH=PATH`. `nbench`
looks for the programs in `build/nano-benchmark`, or in the directory that
the `NALLOC_BUILD` environment variable names.

## Running the benchmarks

```sh
cmake --preset benchmark
cmake --build --preset benchmark
nbench run
nbench run --quick
nbench run --filter 'larson|producer' \
    -v nalloc=build/other/libnalloc.so -v jemalloc=/lib64/libjemalloc.so.2
```

`nbench run` runs every case. `--quick` runs one case of each kind, and the
real programs take most of its time. `--filter` selects cases by a regular
expression, and `-s` selects suites by a regular expression. For example,
`-s 'allocation|threads|containers|latency'` runs the cases without the
probes and the programs.

### Choosing the allocators

The benchmark build also builds mimalloc and jemalloc from source, with the
same compiler and their own default configuration, into
`build/nano-benchmark/allocators/`.

By default, nbench compares nalloc, the glibc allocator, mimalloc, jemalloc
and, if the system has it, gperftools tcmalloc. If the build of mimalloc or
jemalloc is missing, it uses a system copy. It skips a library that does not
replace `malloc` when preloaded.

`-v NAME=VALUE` chooses the allocators instead. The value is one of:

- the path of a library;
- a build directory that holds `libnalloc.so`;
- `git:REF`, which builds `libnalloc.so` of that commit;
- an empty path, for the system allocator.

## Comparing two builds

`nbench ab` runs chosen cases under several libraries. It runs them one at a
time, interleaved and pinned to CPUs, and prints each library's best time,
cycles and instructions per operation. Use it to judge a change: the host's
speed drifts too much for numbers from different minutes to compare.

```sh
nbench ab -v old=build/old/libnalloc.so \
    -v new=build/nano-benchmark/libnalloc.so \
    -c 'map_of_strings/1024;handoff/176/threads:2' -r 5
nbench ab -v base=git:master -v new=build/nano-benchmark \
    -c 'allocation/local/176/64' -r 5
```

`-c` takes case names separated by `;`, and `-r` sets the number of
repetitions. Here `build/old/libnalloc.so` stands for a copy of the library
from an earlier build. `-v NAME=git:REF` builds `libnalloc.so` of that commit
the way the `benchmark` preset does (Release, Clang) and runs it under the
same `nalloc_bench`.

To compare two builds of nalloc in a whole report, name the candidate
`nalloc` and the baseline anything else. The gap list then shows where the
candidate is slower:

```sh
nbench run -v nalloc=build/nano-benchmark -v base=git:master
```

`nbench run --baseline latest` lists, after a run, what changed beyond each
measure's noise since the last full run.

Build both libraries with the same flags. The position of the code alone
moves the fast paths by several cycles.

## How the runs are scheduled

`nbench run` runs every case in a fresh process for every allocator, so that
a case does not inherit the heap of another. Runs go side by side on separate
physical cores, with address space randomization turned off.

All runs of one case, for every allocator and repetition, start together, so
they share the host's conditions. Their placement depends on the number of
threads:

- A single-thread run takes at most half the cores of a last-level cache.
- A run with more threads (`threads:N` in its name) takes a whole group of
  cores that share a cache. When the system reports one cache for all cores,
  nbench assumes groups of eight.
- A run with more threads than a group has runs alone.

Times come out a few percent higher than when cases run one at a time,
because of all-core clock speeds. The effect is the same for every
allocator, and cycle and instruction counts do not change.

Containers of 65,536 elements and more, and `latency`, run alone, as the
programs do. They are bound by memory and slow down with whatever runs
beside them. `--serial` runs everything one at a time.

Every number of a case comes from its best repetition. The host's speed can
drift widely between minutes, and an allocator can have a runaway run.

## The report

`nbench run` writes its report to `build/reports/DATE-COMMIT/`.
`build/reports/latest` points to the last full run. The directory holds:

- `report.md`, the summary described below;
- `report.html`, the same results as one page to browse;
- `results.csv`, one row per run, with absolute values;
- `results.json`, the aggregates, with absolute values;
- `raw/`, the output of every run.

`nbench report DIR` writes `report.md` and `report.html` again from
`results.json`.

### report.md

`report.md` contains, in order:

- the allocators and the host;
- the **gap list**: every case where another allocator's best time beats
  nalloc's by more than 3%, and by more than the spread of nalloc's own runs
  (its median above its best). It is sorted by the ratio, and names the
  counters where nalloc spends noticeably more per operation: instructions,
  branch misses, L1d, L2 and dTLB misses, and faults;
- for each suite and group, the time per operation, cycles, instructions,
  branch misses, cache and TLB misses, faults and resident memory;
- scaling tables, with operations per second at each thread count;
- latency percentiles;
- the pressure and thread probes, and the programs;
- noisy cases, failures and skipped programs.

nalloc's column holds absolute values. Every other value is relative to
nalloc's for the same row and measure: 1.3 means 30% more time, misses or
memory, or 30% more throughput in the scaling tables. A dash (`–`) means
that nalloc's value is 0 and the other's is not.

### report.html

`report.html` shows the geometric means of every counter against a chosen
allocator, every case with all its counters, the latency percentiles, the
probes and the programs. Values can be shown as absolute numbers or relative
to the chosen allocator.

### explorer.html

`build/reports/explorer.html` puts every run on one page. It shows a single
run as above, compares any dimension while holding the others fixed, and
charts a metric across runs. Dimensions include the allocators, the builds,
the machine (named with `--machine`) and tags such as
`--tag governor=performance`.

Times from different sessions compare only relative to nalloc of the same
run, and the page offers that view. `nbench import DIR` adds the runs of
another machine.

## Counters

Every case reports, per operation, these counters of its timed loop:

- user-mode instructions and cycles;
- branch misses;
- L1d read misses;
- L2 misses (the generic cache-miss event, which counts L2 demand misses on
  AMD Zen);
- dTLB read misses;
- minor faults.

Each thread reads its own counters with `perf_event_open`, and the counts
are summed over the threads. A thread that cannot open an event leaves it
out. Opening the counters needs `perf_event_paranoid` set to 2 or less.

The first thread also records the resident memory at the end of the case,
after it has freed everything, and the peak of the process (`VmHWM`).

An operation is an allocate and free pair, unless the case says otherwise.
Multi-thread times are wall time divided by the operations of all threads.
A lower time with more threads therefore means better scaling.

## Cases

The cases form four suites. Each suite is one kind of workload with its own
measures:

| Suite | Workload | Measured |
|---|---|---|
| `allocation` | One thread's allocation patterns. | Per allocate and free pair. |
| `threads` | Workloads across threads. | Per operation of the case. |
| `containers` | Standard containers. | Per element. |
| `latency` | Single calls timed on their own. | Percentiles of `latency/malloc` and `latency/free`. |

A case takes its parameters from its name: the pattern, size, batch, number
of threads, container and number of elements. The explorer compares and
charts along these parameters. For example, scaling is the time along
`threads`.

### Single-thread cases

- `allocation/local/<size>/<batch>` allocates a batch of objects, then frees
  them, without touching the payload. `allocation/small` covers the 24
  strides up to 2,048 bytes.
- `allocation/touched` does the same, and writes one byte per page and the
  last byte.
- `allocation/phase/0/64` cycles its batches through 16, 80, 176, 2048,
  2176, 8193 and 65537 bytes.
- `allocation/resize` reallocates each object, after touching it, to twice
  its size plus one. `allocation/shrink` reallocates it to half.
- `allocation/calloc` uses `calloc`.
- `allocation/aligned/<size>/<batch>/<alignment>` uses aligned allocation.
- `allocation/usable` calls `malloc_usable_size` on each object.
- `rolling/<size>` replaces objects at random among 256 live ones, and
  touches each new one. Size 0 mixes sizes from 16 B to 256 KiB.
- `latency` times every `malloc` and `free` on its own with the tick counter,
  while it replaces objects at random among 4,096 objects of 16 B to 4 MiB.
  It runs for two seconds, or half a second with `--quick`, so that memory
  freed early is given back during the run. It reports p50, p99, p99.9,
  p99.99 and the maximum in nanoseconds. These include the cost of the timer
  itself, which is also reported.
- The container cases use `operator new` and `delete`. `std::list`,
  `std::set` and `std::unordered_set` of 1,024 to 131,072 elements are
  filled and drained (`fill_and_drain`), or kept at a steady size with one
  erase and one insert per step (`rolling`). `map_of_strings` fills an
  `std::unordered_map` with strings longer than the small-string buffer, and
  `vectors_growing` grows 64 vectors one element at a time. An operation is
  an element.

### Multi-thread cases

A case with `threads:N` in its name runs N threads, with N from 1 to 64.

- `allocation/local`, `allocation/touched` and `rolling` run at
  representative sizes, each thread on its own objects. The `fill_and_drain`
  and `rolling` container cases also run with four threads, at 131,072
  elements.
- `handoff/<size>/threads:2`: two threads allocate batches of 256 objects
  and free each other's batch. The two rendezvous per batch are included in
  the time.
- `producer_consumer/threads:N`: N−1 threads allocate and write objects of
  16 B to 1 KiB, and pass them through rings to one thread that frees them
  all, as in xmalloc-test. An operation is an object.
- `larson`: each thread replaces random objects in an array of its own.
  Every round, the threads exit and new ones take over the arrays. Objects
  are therefore freed by threads that did not allocate them, and exited
  threads leave memory behind.
- `thread_churn`: N threads at a time start, allocate and free 64 objects,
  leave 16 objects for the main thread to free, and exit. An operation is a
  thread, and the counters are those of the main thread only.
- `false_sharing/scratch`: each thread frees a small object that the main
  thread allocated for it. It then allocates, writes and frees an object of
  the same size in a loop. An allocator that hands out the freed object or
  its neighbours makes the threads write to one cache line.
  `false_sharing/thrash` does the same without the objects from the main
  thread.

These workloads are synthetic tests of throughput and latency, not traces
of applications.

### Running a case by hand

`nalloc_bench` runs single cases without nbench:

- `--run NAME` runs one case and prints the result as JSON, as nbench reads
  it.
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

`pressure_probe` runs a workload that cannot be served from presized
buffers:

```
pressure_probe threads allocations peak_mb trough_mb waves
```

- The live set cycles between the trough and the peak.
- Sizes range from 16 B to 16 MiB: 70% up to 512 B, 25% up to 64 KiB, 4.5%
  up to 1 MiB, and 0.5% above.
- Lifetimes are random, and one free in twenty crosses threads.
- One byte is written per page of every allocation.

Every two seconds, the probe prints resident and live memory. At the end it
prints the mean ratio of resident to live memory, the CPU time and the
faults. It also prints the memory left after everything is freed, 300 ms
later, and after one more large free.

CTest runs a short version under both the system allocator and nalloc. nbench
runs it as the `pressure` suite, at 1, 4, 8 and 16 threads, or once at four
threads with `--quick`. To run it by hand:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/pressure_probe 1 10000000 512 32 3
```

Read the CPU time together with the ratio of resident to live memory. System
time here is mostly page faults. An allocator that returns memory quickly
lowers the ratio and pays for it in faults. An allocator that never returns
memory does the opposite.

## Thread memory probe

`thread_probe` measures the memory of many threads that each use little:

```
thread_probe threads batch
```

It starts all threads at once. Each thread allocates and frees batches of
`batch` objects in five small sizes, from 16 to 256 bytes, and writes every
object. After twelve rounds, it waits until all threads have finished, and
exits.

The probe prints the resident memory above the start while the threads are
alive, after they exit, and 300 ms and two large allocations later. It also
prints the huge pages the process holds at that point.

nbench runs it as the `thread_memory` suite, alone on the machine: with 64
threads and batches of 16, and with 128 threads and batches of 4096. With
`--quick`, it runs only the second.

The probe shows an allocator whose memory grows beyond what many threads
with little data need, or outlives the threads. Two typical causes are huge
pages that hold memory given back in small pieces, and deep per-thread
caches kept after the threads exit.

## Programs

nbench also runs real programs under each allocator, as the `programs`
suite. It preloads the allocator like it does for the cases, and discards
the programs' output.

| Program | Input | What it exercises |
|---|---|---|
| `clang++` and `g++ -O2` | [compile.cc](../benchmarks/programs/compile.cc) | Standard headers, containers, regex and variant instantiated over several types. |
| `clang++` and `g++ -O2` | [templates.cc](../benchmarks/programs/templates.cc) | Recursive variadic templates, constexpr tables, variant visits and tuples. Heavy on the compiler's own memory. |
| `python3` | [objects.py](../benchmarks/programs/objects.py) | Dicts, lists and strings built and dropped, a JSON round trip, and sorting. |
| `python3` | [json_objects.py](../benchmarks/programs/json_objects.py) | 300,000 JSON records built and round-tripped. |
| `perl` | [nested.pl](../benchmarks/programs/nested.pl) | Hashes of arrays of hashes. |
| `lua` | [objects.lua](../benchmarks/programs/objects.lua) | Nested records. |
| `php` with `USE_ZEND_ALLOC=0` | [objects.php](../benchmarks/programs/objects.php) | Nested records. |
| `gawk` and `perl` | Generated text | Counting the words of the text. |
| `tr`, `sort -S 1G`, `uniq` | Generated text | Splitting the text into lines, then sorting, counting and ranking them: over a hundred MB of lines. |
| `xz -1` | Generated text | A compression and decompression round trip. |
| `jq` | A generated JSON array of 200,000 records | Filtering the records. |
| Graphviz `dot` | A generated graph of 3,000 nodes | Laying out the graph. |
| `git pack-objects` | A generated repository of 1,500 commits | Packing the objects with four threads. |

The generated text has 2.4 million words drawn from 200,000 distinct ones.
nbench writes the generated inputs once per run.

Each Python program runs twice: once with Python's own small-object
allocator, and once with `PYTHONMALLOC=malloc`. PHP runs with
`USE_ZEND_ALLOC=0`. In both cases, every object then goes through the
allocator under test.

A program that is not installed is skipped. The programs run one at a time,
alone on the machine, because a program bound by memory slows down with
whatever else runs beside it.

Each program runs under `/usr/bin/time` and, when it is available,
`perf stat`. The report gives the wall time of the best repetition and, for
that run:

- user and system time;
- cycles, instructions and their ratio;
- L2, dTLB and branch misses, and DRAM demand fills, in user mode;
- minor and major faults;
- context switches;
- peak resident memory.

The six hardware events fit in the core's counters, so none of them are
multiplexed. Where perf does not know the DRAM event, L1d misses take its
place.

## Footprint probe

`malloc_probe` measures the memory that a simple allocation pattern leaves
resident. It calls the standard `malloc` and `free`, so `LD_PRELOAD` chooses
the allocator.

The probe runs two cycles. Each cycle allocates 8,192 objects of 2,048 bytes,
writes to them and frees them. It then allocates, writes and frees one
object of 16 MiB.

After each stage, the probe reports:

- the live requested bytes;
- the minor faults of the stage, and the major faults so far;
- the current resident memory and `AnonHugePages` of the process, from
  `/proc/self/smaps_rollup`;
- the peak resident memory reported by the kernel through `getrusage`.

The probe does not allocate while it reports. It uses a fixed buffer on the
stack and reads files with system calls. It writes to its own array of
pointers before it measures the baseline.

The resident memory includes the executable, the libraries, the allocator's
metadata and the payload. Compare the stages by current resident memory,
not by the peak. The probe calls no allocator-specific function to collect,
trim or report statistics.

`malloc_probe --sparse` tests reuse across sizes. It allocates and writes
65,536 objects of 80 bytes, and frees all but every 256th one. It then
allocates and writes 65,536 objects of 256 bytes. Finally it frees those
objects, checks the contents of the surviving 80-byte objects, and frees
them too. The first cycle shows cold reuse across sizes, and the second
shows warm reuse.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_probe --sparse
```

## Duplicate check

[experiments/duplicates.c](../experiments/duplicates.c) checks that an
allocator never hands out the same memory twice. It writes a random id into
every live object, and checks the id after the allocation and again before
each free. The CMake build does not build it. Compile it by hand and run it
under any preload library:

```sh
cc -O2 -o build/duplicates experiments/duplicates.c
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" \
  build/duplicates COUNT MODE SIZE ROUNDS
```

`MODE` sets the order of the frees: 0 in order, 1 shuffled, 2 reversed, and
3 shuffled with varying sizes. The program prints `ok` when every check
passes. For example, this loop covers several sizes in every mode:

```sh
for size in 16 24 48 64 100 176 256 512 1000; do
  for mode in 0 1 2 3; do
    LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" \
      build/duplicates 200000 $mode $size 6
  done
done
```
