# Allocator benchmarks

Google Benchmark 1.9.5 is optional (`NALLOC_BUILD_BENCHMARKS=ON`) and fetched by
archive SHA-256. The public malloc driver calls libc symbols directly from C++;
the allocator remains C17.
The [Google Benchmark guide](https://google.github.io/benchmark/user_guide.html)
documents filtering, repetitions, JSON reports, and CPU/real-time timers.

## Comparisons through LD_PRELOAD

`malloc_bench` links only Google Benchmark and platform libraries. Every
allocator runs the identical executable, calling malloc/free/realloc directly;
there are no allocation adapters or `na_heap_*` calls. Compilation disables
builtin allocation optimizations. `dlsym`/`dladdr` only verify bindings before
timing, checking all four basic allocation symbols and optionally the inode of
`ALLOCATOR_EXPECT_LIBRARY`. The resolved provider is recorded in JSON context.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  taskset -c 2 build/nano-benchmark/malloc_bench \
  --benchmark_filter='^allocation/local/16/64/threads:1$' \
  --benchmark_min_time=0.05s --benchmark_out=build/malloc.json
```

Arguments are requested size and batch count. Timing is per complete
allocation/free pair, with realloc included in the resize cases. Local cases
leave payload untouched; touched/phase/resize write one byte per native page
and the final input byte. Phase cycles 16/80/176/2048/2176/8193/65537 bytes
between batches. Resize requests twice the input size plus one. Batches and
pointer-array handling are included. One/four-thread local and touched cases
use Google Benchmark's worker CPU timing; they measure independent per-thread
traffic, not producer/consumer transfers. Minor faults per item use thread
rusage around the loop and include loop-entry/exit overhead, excluding startup.

`allocation/small` covers all 24 small class strides with batches of 64 on one
thread. Rolling cases now also include 176 and 2,048 bytes. Together with the
existing workloads, the public driver exposes 66 cases. These additions expose
the frequent refills of upper small classes without changing span geometry.

Run each case in a fresh process when comparing allocators: their process heap
also serves Google Benchmark, C++ runtime, and loader allocations. The
[recorded runner](../measurements/2026-09-07-preload/run.py) rotates allocator
order across three fresh-process repetitions and records commands, library
hashes, CPU affinity, binding checks, and raw JSON. It does not change retention
or THP settings. These are default-policy results, not equal-retention results.

`malloc_probe` also uses standard malloc/free with preload selection. Two cycles
allocate 8192 objects of 2048 bytes, touch, free, then allocate/touch/free one
16-MiB object. It reports live requested bytes, stage minor faults, cumulative
major faults, current process RSS/AnonHugePages from smaps_rollup, and kernel
peak RSS from getrusage. Reports use a fixed stack buffer and syscall reads;
the pointer array is touched before baseline. Stage fault deltas exclude report
parsing. RSS includes the executable, libraries, metadata, and payload. Kernel
peak RSS includes pre-exec launcher history and uses different accounting from
smaps; use current RSS for the stage comparison.
There is no allocator-specific collection, trim, or statistics call.

`malloc_probe --sparse` allocates and touches 65,536 80-byte objects, keeps every
256th object live, and allocates/touches 65,536 256-byte objects. It then returns
the target objects, checks the survivors' contents, and returns the survivors.
Two cycles show cold cross-size reuse and subsequent warm reuse. The pointer
table is touched before the baseline; stage RSS includes its fixed footprint.
The default probe touches only its smaller table prefix. The
[span geometry study](../measurements/2026-09-08-spans/README.md) records how
larger fixed spans trade fewer refills for more pages pinned by survivors.

```sh
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_probe --sparse
```

The [initial results](../measurements/2026-09-07-preload/README.md) identify
compatibility and page-reuse gaps. Internal benchmarks below remain useful for
isolating those mechanisms; they are not allocator comparisons.

The [fast-path measurement](../measurements/2026-09-07-fastpath/README.md)
compares the preceding preload library with the LTO build using the identical
executable. Its runner covers all 22 public configurations in fresh processes,
with five paired repetitions, plus external perf instruction/cycle samples.
No compiler optimization is applied across the benchmark/allocator boundary:
LD_PRELOAD remains the only allocator selection mechanism.

The [next measurement](../measurements/2026-09-07-hits/README.md) compares the
LTO baseline, specialized allocation/root lookup, and jemalloc with all 28
public configurations. `rolling` replaces pseudorandom slots among 256 live

The [initial results](../measurements/2026-09-07-preload/README.md) identify
compatibility and page-reuse gaps of the design that preceded the current one.
`rolling` replaces pseudorandom slots among 256 live positions, touching each new
object's pages; its argument selects a constant size, or `0` for a mixture from
16 B through 262145 B. `handoff` has two workers allocate batches of 256 and free
the peer's batch. Two release/acquire rendezvous per batch prevent premature
reuse; their CPU cost is included. These workloads expose overlapping lifetimes
and remote returns; they are synthetic throughput tests, not application traces
or tail-latency measurements.

```sh
cmake --preset benchmark
cmake --build --preset benchmark
ctest --preset benchmark
taskset -c 2 build/nano-benchmark/malloc_bench --benchmark_filter='rolling/'
```

`measurements/2026-09-21-redesign/README.md` records the cycle and instruction
counts (`perf stat -e instructions:u,cycles:u,branch-misses:u`, pinned, interleaved
runs, best of three) that were used to develop the current allocator; wall-clock
timings on the development host drift by up to 2x between minutes, so compare
libraries only in one interleaved session.
