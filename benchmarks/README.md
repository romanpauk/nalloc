# nalloc bench

`nalloc_bench` is one program of cases (`NALLOC_BUILD_BENCHMARKS=ON`), built on
the [nbench](https://github.com/romanpauk/nbench) harness, that calls the standard
allocation functions directly: the allocator under test is chosen by
`LD_PRELOAD`, and every allocator runs the identical executable. The harness
allocates nothing itself, so the process heap serves only the cases, the C++
runtime and the loader. Before anything runs, listing the cases too, the program
checks which library provides malloc, free, calloc and realloc, and, with
`ALLOCATOR_EXPECT_LIBRARY`, that it is that library. `nbench run`, configured by
`benchmarks/nbench_conf.py`, runs it, `pressure_probe`, `thread_probe` and a few
real programs under several allocators and writes a report.

nbench is installed with `uv tool install git+https://github.com/romanpauk/nbench`
(or run with `uv run --with nbench@git+https://github.com/romanpauk/nbench
nbench ...`); it needs Python 3.14. The build fetches its harness at the commit
`CMakeLists.txt` names; `-DFETCHCONTENT_SOURCE_DIR_NBENCH=PATH` builds against a
local checkout instead.

```sh
cmake --preset benchmark
cmake --build --preset benchmark
nbench run                         # every case
nbench run --quick                 # one case of each kind; the programs take most of it
nbench run --filter 'larson|producer' -v nalloc=build/other/libnalloc.so -v jemalloc=/lib64/libjemalloc.so.2
```

## Comparing two builds

`nbench ab` runs chosen cases under several libraries, one at a time,
interleaved and pinned, and prints each library's best time, cycles and
instructions per operation. It is how a change is judged, since the host drifts
too much for numbers from different minutes to compare:

```sh
nbench ab -v old=/tmp/old.so -v new=build/nano-benchmark/libnalloc.so \
    -c 'map_of_strings/1024;handoff/176/threads:2' -r 5
nbench ab -v base=git:main -v new=build/nano-benchmark -c 'allocation/local/176/64' -r 5
```

`-v NAME=git:REF` builds `libnalloc.so` of that commit as the benchmark preset
does (Release, clang) and runs it under the same `nalloc_bench`.

`experiments/duplicates.c` checks that no slot is handed out twice, over sizes and
free orders, under any preload library.

## The report

`nbench run` runs every case in a fresh process for every allocator, so a case
does not inherit another's heap. Runs go side by side on separate physical
cores, with address randomization off. The runs of one case, every allocator and
repetition, start together, so they share the host's conditions; single-thread
runs take at most half the cores of a last-level cache, a run with more threads
(`threads:N` in its name) takes a whole cache group (groups of eight cores are
assumed when the system reports one cache for all), and one with more threads
than a group runs alone. Times come out a few percent higher than one at a time,
from all-core clocks, alike for every allocator; cycle and instruction counts
match. Containers of 65536 elements and more, and `latency`, run alone, as the
programs do: bound by memory, they slow down with whatever runs beside them.
`--serial` runs one at a time. Every number of a case comes from its best
repetition, because this host drifts by up to 2x between minutes and an
allocator can have a runaway run.

The benchmark build also builds mimalloc and jemalloc from source with the same
compiler and their own default configuration, into
`build/nano-benchmark/allocators/`. By default nbench compares nalloc, glibc,
those two (or system copies if they are missing) and gperftools tcmalloc if the
system has it, and skips a library that does not replace malloc when preloaded.
`-v NAME=PATH` chooses them instead: a library, a build directory holding
`libnalloc.so`, `git:REF`, or an empty path for the system allocator.

`build/reports/DATE-COMMIT/` (`build/reports/latest` the last full run) holds:

- `report.md`: the allocators and host; a **gap list**, every case where another
  allocator's best is faster than nalloc's by more than 3% and more than nalloc's
  median is above its best, sorted by the ratio, with the counters where nalloc
  spends noticeably more per operation (instructions, branch misses, L1d, L2 and
  dTLB misses, faults); per suite and group, time per operation, cycles,
  instructions, branch misses, cache and TLB misses, faults and resident memory;
  scaling tables (operations per second at each thread count); latency
  percentiles; the pressure and thread probes; the programs; noisy cases,
  failures and skipped programs. nalloc's column is absolute and every other
  value is relative to nalloc's for the same row and measure: 1.3 is 30% more
  time, misses or memory (or throughput, in the scaling tables); "–" where
  nalloc's value is 0 and the other's is not.
- `report.html`: the same results as one page to browse: geometric means of
  every counter against a chosen allocator, every case with all its counters,
  the latency percentiles, the probes and the programs, as absolute values or
  relative to the chosen allocator. `nbench report DIR` writes both again.
- `results.csv`, one row per run, and `results.json`, the aggregates, with the
  absolute values, and `raw/`, the output of every run.

`build/reports/explorer.html` puts every run on one page: a run as above, any
dimension compared with the others held (allocators, builds, machines named with
`--machine`, tags such as `--tag governor=performance`), and a metric over the
runs. Times of different sessions compare relative to nalloc of the same run,
which the page offers. `nbench import DIR` adds the runs of another machine.

To compare two builds of nalloc in a whole report, name the candidate `nalloc`
and the baseline anything else; the gap list then shows where the candidate is
slower:

```sh
nbench run -v nalloc=build/nano-benchmark -v base=git:main
```

`nbench run --baseline latest` lists, after a run, what changed past each
measure's noise since the last full one. Build both with the same flags: code
position alone moves the fast paths by several cycles.

## Counters

Every case reports per operation the user-mode instructions, cycles, branch
misses, L1d read misses, L2 misses (the generic cache-miss event, L2 demand
misses on Zen) and dTLB read misses of the timed loop, read with
`perf_event_open` by each thread for itself and summed over threads (a thread
that cannot open an event leaves it out), and minor faults. The first thread adds
resident memory at the end of the case, after it has freed everything, and the
process's peak (`VmHWM`). Opening counters needs `perf_event_paranoid` of 2 or
less. An operation is an allocate/free pair unless the case says otherwise;
multi-thread times are wall time over the operations of all threads, so a lower
time with more threads means better scaling.

## Cases

The cases are in four suites, each a kind of workload with its own metrics:
`allocation` (one thread's patterns, per allocate/free pair), `threads`
(cross-thread workloads), `containers` (per element) and `latency` (the
percentiles of single calls, `latency/malloc` and `latency/free`). A case's
parameters (pattern, size, batch, threads, container, elements) come from its
name, so the explorer compares and charts along them: scaling is time along
`threads`.

One thread:

- `allocation/local/<size>/<batch>`: a batch of objects allocated, then freed;
  payload untouched. `allocation/small` covers the 24 strides through 2,048 bytes.
- `allocation/touched`: the same, writing one byte per page and the last byte.
- `allocation/phase/0/64`: batches cycle through 16, 80, 176, 2048, 2176, 8193
  and 65537 bytes.
- `allocation/resize` and `allocation/shrink`: realloc to twice the size plus one,
  or to half, after touching the object.
- `allocation/calloc`, `allocation/aligned/<size>/<batch>/<alignment>` and
  `allocation/usable` (`malloc_usable_size` of each object).
- `rolling/<size>`: pseudorandom replacement among 256 live objects, touching each
  new one. Size 0 mixes 16 B through 256 KiB.
- `latency`: every malloc and free of a random replacement among 4,096 objects of
  16 B to 4 MiB timed on its own with the tick counter, for two seconds
  (half a second with `--quick`), so that memory freed early is given back during
  the run: p50, p99, p99.9, p99.99
  and the maximum, in nanoseconds including the timer's own cost (reported).
- Containers through `operator new` and `delete`: `std::list`, `set` and
  `unordered_set` filled and drained (1,024 and 131,072 elements) or kept at a
  steady size with one erase and one insert per step, an `unordered_map` of strings
  longer than the small-string buffer, and 64 vectors growing one push at a time.
  Operations are elements.

Threads (`threads:N`, 1 to 64 on this 32-CPU host):

- `allocation/local`, `allocation/touched` and `rolling` at representative sizes,
  every thread on its own objects, and the steady-size containers at four threads.
- `handoff/<size>/threads:2`: two threads allocate batches of 256 and free the
  peer's batch, with two rendezvous per batch included in the time.
- `producer_consumer/threads:N`: N−1 threads allocate and write objects of 16 B to 1 KiB
  and pass them through rings to one thread that frees them all, as in
  xmalloc-test. Operations are objects.
- `larson`: each thread replaces random objects in an array of its own; every
  round the threads exit and new ones take over the arrays, so objects are freed
  by threads that did not allocate them and exited threads leave memory behind.
- `thread_churn`: N threads at a time start, allocate and free 64 objects, leave 16
  for the main thread to free, and exit. Operations are threads; counters are the
  main thread's only.
- `false_sharing/scratch`: each thread frees a small object the main thread
  allocated for it, then allocates, writes and frees one of the same size in a
  loop; an allocator that hands out the freed object or its neighbours makes the
  threads write one cache line. `false_sharing/thrash` does the same without the
  objects from the main thread.

Single cases by hand, pinned (`--run NAME` prints the result as JSON, as nbench
reads it; `--filter TEXT` runs every case whose name contains TEXT in one
process, as a table):

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  taskset -c 2 build/nano-benchmark/nalloc_bench --run allocation/local/16/64/threads:1
```

These workloads are synthetic throughput and latency tests, not application
traces.

## Allocation pressure

`pressure_probe threads allocations peak_mb trough_mb waves` runs a workload that
cannot be served from presized buffers: a live set that cycles between the trough
and the peak, sizes from 16 B to 16 MiB (70% up to 512 B, 25% up to 64 KiB, 4.5% up
to 1 MiB, 0.5% above), random lifetimes, one free in twenty crossing threads, and one
byte written per page of every allocation. It prints resident and live memory every
two seconds, the mean resident/live ratio, CPU time, faults, and the memory left
after everything is freed, 300 ms later and after one more large free. CTest runs a
short version under both allocators, and nbench (suite `pressure`) runs it at 1,
4, 8 and 16 threads, or once at 4 threads with `--quick`. By hand:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/pressure_probe 1 10000000 512 32 3
```

Read CPU time (system time is page faults) against the resident/live ratio: an
allocator that returns memory quickly lowers the ratio and pays in faults, and one
that never returns it does the opposite.

## Thread memory

`thread_probe threads batch` starts the threads at once; each allocates and
frees batches of `batch` objects in five small sizes (16 to 256 bytes, every
object written), twelve rounds, waits until all have, and exits. It prints
resident memory above the start while the threads are alive, after they exit,
and 300 ms plus two large allocations later, and the huge pages the process holds
then. nbench (suite `thread_memory`) runs it at 64 threads with batches of 16 and at
128 threads with batches of 4096, or only the second with `--quick`, alone on the
machine; `-s 'allocation|threads|containers|latency'` runs the cases alone,
without the probes and programs. It
shows an allocator whose memory grows past what
many threads with little data use, or outlives them: huge pages over memory
given back in small pieces, deep per-thread caches kept after the threads exit.

## Programs

nbench (suite `programs`) also runs real programs under each allocator, by
`LD_PRELOAD` like the cases, their output discarded: clang++ and g++
compiling `programs/compile.cc` (standard headers, containers, regex and variant
instantiated over several types) with `-O2`, and `programs/templates.cc`
(recursive variadic templates, constexpr tables, variant visits and tuples,
heavy on the compiler's own memory) the same way; Python running
`programs/objects.py` (dicts, lists and strings built and dropped, a JSON round
trip, sorting), once with Python's own small-object allocator and once with
`PYTHONMALLOC=malloc`, so that every object goes through the allocator under
test; gawk and perl counting the words of a generated text of 2.4 million words
drawn from 200,000 distinct ones; a shell pipeline that splits that text into
lines and sorts, counts and ranks them (`sort -S 1G`, over a hundred MB of
lines); an `xz -1` compression and decompression round trip; perl building
hashes of arrays of hashes (`programs/nested.pl`); Python building and round
tripping 300,000 JSON records (`programs/json_objects.py`), with its own
allocator and with `PYTHONMALLOC=malloc`; Lua (`programs/objects.lua`) and PHP
with `USE_ZEND_ALLOC=0` (`programs/objects.php`) building the same nested
records, so that every object goes through the allocator under test; jq
filtering a generated JSON array of 200,000 records; Graphviz `dot` laying out a
generated graph of 3,000 nodes; and `git pack-objects` with four threads over a
generated repository of 1,500 commits. A program that is not installed is
skipped, and the generated inputs are written once per run. They run one
at a time, alone on the machine: side by side, a program bound by memory slows down with whatever else
runs. Each runs under `/usr/bin/time` and, when there is one, `perf stat`; the
report gives wall time of the best repetition and, for that run, user and system
time, cycles, instructions and their ratio, L2, dTLB and branch misses and DRAM
demand fills (user mode), minor and major faults, context switches and peak
resident memory. Six hardware events fit the core's counters, so none are
shared; where perf does not know the DRAM event, L1d misses take its place.

## Footprint probe

`malloc_probe` uses standard malloc/free with preload selection. Two cycles
allocate 8192 objects of 2048 bytes, touch, free, then allocate/touch/free one
16-MiB object. It reports live requested bytes, stage minor faults, cumulative
major faults, current process RSS/AnonHugePages from smaps_rollup, and kernel peak
RSS from getrusage. Reports use a fixed stack buffer and syscall reads; the pointer
array is touched before the baseline. RSS includes the executable, libraries,
metadata, and payload; use current RSS, not peak, for the stage comparison. There is
no allocator-specific collection, trim, or statistics call.

`malloc_probe --sparse` allocates and touches 65,536 80-byte objects, keeps every
256th object live, and allocates/touches 65,536 256-byte objects. It then returns
the target objects, checks the survivors' contents, and returns the survivors. Two
cycles show cold cross-size reuse and subsequent warm reuse.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_probe --sparse
```
