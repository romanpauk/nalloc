# Allocator benchmarks

Google Benchmark 1.9.5 is optional (`NALLOC_BUILD_BENCHMARKS=ON`) and fetched by
archive SHA-256. The driver calls libc symbols directly from C++; the allocator
remains C17. The [Google Benchmark guide](https://google.github.io/benchmark/user_guide.html)
documents filtering, repetitions, JSON reports, and CPU/real-time timers.

## Comparisons through LD_PRELOAD

`malloc_bench` links only Google Benchmark and platform libraries. Every allocator
runs the identical executable, calling malloc/free/realloc directly; there are no
allocation adapters or `nalloc_heap_*` calls. Compilation disables builtin allocation
optimizations. `dlsym`/`dladdr` only verify bindings before timing, checking all
four basic allocation symbols and optionally the inode of `ALLOCATOR_EXPECT_LIBRARY`.
The resolved provider is recorded in the JSON context.

```sh
cmake --preset benchmark
cmake --build --preset benchmark
ctest --preset benchmark
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  taskset -c 2 build/nano-benchmark/malloc_bench \
  --benchmark_filter='^allocation/local/16/64/threads:1$' \
  --benchmark_min_time=0.05s --benchmark_out=build/malloc.json
```

Run each case in a fresh process when comparing allocators: the process heap also
serves Google Benchmark, the C++ runtime, and the loader. Pin to one CPU, alternate
the allocators between repetitions and keep the best, because timings on a shared
or virtualized host drift by up to 2x between minutes.

## Cases

- `allocation/local/<size>/<batch>`: per allocate/free pair; a batch of objects is
  allocated, then freed. Payload is left untouched. `allocation/small` covers the
  24 strides through 2,048 bytes with batches of 64.
- `allocation/touched/<size>/<batch>`: the same, writing one byte per native page
  and the last byte of each object.
- `allocation/phase/0/64`: batches cycle through 16, 80, 176, 2048, 2176, 8193 and
  65537 bytes.
- `allocation/resize/<size>/<batch>`: realloc to twice the size plus one, timed
  with the allocation.
- `rolling/<size>`: pseudorandom replacement among 256 live positions, touching
  each new object's pages. Size `0` mixes 16 B through 262145 B.
- `handoff/<size>/threads:2`: two workers allocate batches of 256 and free the
  peer's batch. Two release/acquire rendezvous per batch prevent premature reuse;
  their cost is included, which makes the case sensitive to where the OS places the
  two threads.

One- and four-thread cases use Google Benchmark's worker CPU timing: they measure
independent per-thread traffic, not producer/consumer transfers. Minor faults per
item come from thread `rusage` around the loop. Batches and pointer-array handling
are included in the timing. These workloads are synthetic throughput tests, not
application traces or tail-latency measurements.

## Hardware counters

Timings alone cannot resolve differences under about 10% on a shared host. For
code changes, count user-mode instructions, cycles, branches and mispredictions of
the same pinned workload in both libraries, interleaved, best of three or more:

```sh
LD_PRELOAD=libA.so perf stat -x, -e instructions:u,cycles:u,branches:u,branch-misses:u \
  taskset -c 5 ./probe
```

The probe is a loop over one size: a batch of 64 allocations then 64 frees, or
replacement of random slots among 256 live objects, touching each new object.
Divide the counts by the number of pairs. Cover 16, 176, 2048, 8192, 65537 and
1000000 bytes. For hand-off, time only the allocation and free loops of two pinned
threads, not the waits. For resident memory, read `/proc/self/statm` around
allocating a size mix, freeing 90%, and allocating again, and per thread with
100 threads each using ten classes.

## Containers

`containers_bench` runs standard containers through `operator new` and `operator
delete`, which reach the allocator selected by the environment: `std::list`,
`std::set` and `std::unordered_set` filled and drained in a different order
(1,024 and 131,072 elements, and four threads each with its own containers), the
same three with one erase and one insert per step over a container of steady size,
an `unordered_map` of strings longer than the small-string buffer, and 64 vectors
growing one push at a time. Time is per element; the multi-thread rows report the
aggregate rate. Run it like `malloc_bench`, pinned and interleaved between allocators.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/containers_bench --benchmark_filter='rolling'
```

## Allocation pressure

`pressure_probe threads allocations peak_mb trough_mb waves` runs a workload that
cannot be served from presized buffers: a live set that cycles between the trough
and the peak, sizes from 16 B to 16 MiB (70% up to 512 B, 25% up to 64 KiB, 4.5% up
to 1 MiB, 0.5% above), random lifetimes, one free in twenty crossing threads, and one
byte written per page of every allocation. It prints resident and live memory every
two seconds, the mean resident/live ratio, CPU time, faults, and the memory left
after everything is freed, 300 ms later and after one more large free. CTest runs a
short version under both allocators. For a comparison:

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/pressure_probe 1 10000000 512 32 3
```

Read CPU time (system time is page faults) against the resident/live ratio: an
allocator that returns memory quickly lowers the ratio and pays in faults, and one
that never returns it does the opposite.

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
