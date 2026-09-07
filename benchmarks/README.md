# Allocator benchmarks

Google Benchmark 1.9.5 is optional (`NALLOC_BUILD_BENCHMARKS=ON`) and fetched by
archive SHA-256. Internal drivers are C++ around C workloads. The public malloc
driver calls libc symbols directly from C++; the allocator remains C17.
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

The [initial results](../measurements/2026-09-07-preload/README.md) identify
compatibility and page-reuse gaps. Internal benchmarks below remain useful for
isolating those mechanisms; they are not allocator comparisons.

```sh
cmake --preset benchmark
cmake --build --preset benchmark
ctest --preset benchmark
cmake --build --preset benchmark --target check

taskset -c 2 build/nano-benchmark/range_bench \
  --benchmark_filter='run/(fixed|sparse|variable|mixed|fragmented_miss)/' \
  --benchmark_min_time=0.08s --benchmark_min_warmup_time=0.02 \
  --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true \
  --benchmark_out=build/nano-benchmark/local.json \
  --benchmark_display_aggregates_only=true

taskset -c 2,3 build/nano-benchmark/range_bench \
  --benchmark_filter='run/remote/' \
  --benchmark_min_time=0.08s --benchmark_min_warmup_time=0.02 \
  --benchmark_repetitions=5 --benchmark_out=build/nano-benchmark/remote.json \
  --benchmark_display_aggregates_only=true
```

Choose CPUs that exist and are available. Remote runs need at least two CPUs;
the mask above constrains both threads without individually fixing their CPU.
No frequency, THP, or scheduler settings are changed by the harness.

Names end in `capacity/count/batch/alignment`, all measured in logical units.
Timing is **per allocation/free pair**, including the C workload call and ID
array handling, using `KeepRunningBatch(batch)` normalization. For
`fragmented_miss`, it is per unsuccessful allocation attempt instead. It is
never malloc-only latency. Remote real time includes allocation, one batch
handoff, a real worker thread's frees, and owner collection; its CPU time sums
the process threads. There are no timed thread starts, mallocs, or memsets.

| Pattern | Timed work |
|---|---|
| fixed | fill a batch of one-unit slots, then return it in allocation order |
| sparse | keep the first 4,032 units live and cycle the final 64 |
| variable | batch contiguous 17- or 65-unit runs, including word crossings |
| mixed | keep every fourth 8-unit allocation; cycle 4/8/12-unit runs in the holes |
| fragmented_miss | alternate 8 occupied and 8 free units; request 17 |
| remote | allocate locally, return from one worker, then acquire-collect |

The 4,096-unit fixed cases stress search scaling beyond the proposed small-span
capacity (at most 256 slots on the 4-KiB page profile). The kernel returns unit
indices; these tests do not include byte-address routing, payload touching, size
classification, page acquisition, or a public malloc ABI. There is no comparison
against another allocator. `metadata_bytes` is the calculated active span
storage, including the descriptor, excluding harness storage/padding. It is not
measured RSS, committed memory, or a count of memory accesses. Synthetic maps
are prepared before timing; the harness itself allocates and initializes test
storage independently of allocator policy.

CTest runs all 12 span configurations with `--benchmark_dry_run`; its purpose is to
catch broken workload setup and allocation expectations. Reported benchmark
errors also fail the CTest smoke test. For instrumented checks of this driver:

```sh
cmake --preset sanitize -DNALLOC_BUILD_BENCHMARKS=ON -DCMAKE_CXX_COMPILER=clang++
cmake --build --preset sanitize
ctest --preset sanitize
```

The same override works with `tsan`. These are correctness checks only. Use a
fresh unsanitized Release process for every performance report. The separate
`reuse_probe` measures payload residency and native-page refaults.

Hardware counters can be collected without adding probes to the kernel:

```sh
taskset -c 2 perf stat -r 3 -x, \
  -e cycles,instructions,L1-dcache-loads,L1-dcache-load-misses,minor-faults \
  build/nano-benchmark/range_bench --benchmark_filter='^run/sparse/' \
  --benchmark_min_time=5000000x
```

These counters include process startup, fixture setup, and the harness. They
are corroborating process-level evidence, not exact kernel-only loads/cycles.
Event availability depends on the host. Five million sparse attempts take
about a minute per repetition with the original linear scan; use a smaller
fixed iteration count for a smoke check, and record that change.

The optional upstream `BENCHMARK_ENABLE_LIBPFM=ON` setting can enable Google
Benchmark's own performance-counter support when libpfm development files are
installed. It is not required by this project or the recorded measurements.

## Shared page provider (Linux)

`pages_bench` uses the same Google Benchmark build, with a C workload and a C++
driver. It has 14 configurations: 1/16/65-page runs, batches, one/four threads,
and retained/touched modes. Names are `pages/pattern/count/batch/real_time/threads:N`.
Each iteration is one page-run take/give pair, including token storage and,
in touched mode, one byte written per native page. These are provider refill
costs, not the intended per-object fast path.

```sh
taskset -c 2 build/nano-benchmark/pages_bench \
  --benchmark_filter='threads:1$' \
  --benchmark_min_time=0.05s --benchmark_min_warmup_time=0.01 \
  --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true \
  --benchmark_out=build/nano-benchmark/pages-single.json
taskset -c 2-5 build/nano-benchmark/pages_bench \
  --benchmark_filter='threads:4$' \
  --benchmark_min_time=0.05s --benchmark_min_warmup_time=0.01 \
  --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true \
  --benchmark_out=build/nano-benchmark/pages-shared.json
```

Threads share one pool and synchronize at Google Benchmark loop entry/exit.
Before timing, setup allocates and returns the combined batch capacity, touching
it only for touched cases. Warmup precedes measurement. Creation/destruction and
root counting are outside the loop; contention may still force new mappings
inside it. `roots` reports the final shared root count once, not once per thread.
Separate native-page maps persist until fixture teardown. No trim runs here.

Both time columns sum the corresponding worker times and divide by combined
iterations. `UseRealTime` selects wall time for calibration and rate counters.
For four threads, `items_per_second` divides combined work by average worker
elapsed time; it is an aggregate rate estimate, not an end-to-end application
throughput measurement. Wall nanoseconds are average worker time per pair,
including batch costs, not a sampled distribution of individual call latency.
The CPU mask constrains threads without assigning one CPU to each.

CTest also runs all 14 page-provider configurations in a smoke test. The
separate `pages_probe` includes the costs excluded from warm bookkeeping:
mapping/activation, application page touches, partial-root discard and refaults.
`pages_probe --huge` requests THP and reports actual AnonHugePages at each stage.
Its RSS columns describe the payload mapping, not whole-process memory use.

## Spans with pointer lookup (Linux)

`block_bench` exercises the integrated descriptor, page routing, and guarded
directory through C workloads. There are 16 configurations. Names end in
`pages/stride/count/batch`: native payload pages per span, bytes per unit, units
per allocation, and allocations per batch. One-page spans use fixed slots;
16-page spans use variable runs. All cases leave payload untouched.

| Pattern | Timed work | Reported unit |
|---|---|---|
| local | take a batch from an already active span, then give with its known descriptor | CPU ns per pair |
| cycle | open a retained span, take/give one object, close the span | CPU ns per whole cycle |
| remote | take a batch, hand pointers to a worker, look up and post each return, collect | wall ns per pair; CPU sums both threads |
| lookup | find the span for one live pointer in each of 1/64/512/1,024 roots | CPU ns per lookup |

For lookup, only `batch` controls geometry: each entry gets an entire nominal
root as one fixed span with a native-page stride. The first three displayed
arguments are placeholders. Every root remains occupied to force distinct
backing. Its single object remains untouched. `max_chain` counts the longest
directory bucket outside timing; it is an observed chain length, not a bound.
On a 4-KiB host, the largest case reserves 2 GiB of payload plus metadata and
guards. It does not touch 2 GiB of payload. Timing does not measure its RSS.

Fixture creation, mapping, thread starts, chain counting, and destruction are
outside the timer. Cycle setup opens and closes once to retain backing; its
timed iterations still include bitmap initialization, route publication, page
claims/returns, and span collection. Local give knows the descriptor; only
remote and lookup include pointer routing. The original local/cycle/remote/lookup cases exclude owner adoption. No case
implements size selection, public malloc, or an application-touch workload.

```sh
taskset -c 2 build/nano-benchmark/block_bench \
  --benchmark_filter='block/(local|cycle|lookup)/' \
  --benchmark_min_time=0.05s --benchmark_min_warmup_time=0.01 \
  --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true \
  --benchmark_out=build/nano-benchmark/block-local.json
taskset -c 2,3 build/nano-benchmark/block_bench \
  --benchmark_filter='block/remote/' \
  --benchmark_min_time=0.05s --benchmark_min_warmup_time=0.01 \
  --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true \
  --benchmark_out=build/nano-benchmark/block-remote.json
taskset -c 2 build/nano-benchmark/block_probe
taskset -c 2 build/nano-benchmark/block_probe --huge
```

The probe activates one fixed span per native page, then touches one 16-byte
object in each. This intentionally spreads allocations across the root; a
future heap's class selection is not being simulated. It retains one survivor,
retypes other pages as variable spans, explicitly trims, and refills. Metadata
residency counts the whole root metadata body and the shared directory with
`mincore`; payload RSS and actual THP backing come from `smaps`. Stage fault
deltas include allocator, application, and any process activity before the
report; report parsing and fixture initialization are outside those deltas.

The [recorded results](../measurements/2026-09-07-block/README.md) include three
fresh processes for each probe mode and raw Google Benchmark repetitions.
GoogleTest correctness coverage is described in the [test guide](../tests/README.md).

## Ownership transitions

The same `block_bench` fixture and worker queue add five configurations:

| Pattern | Timed work | Reported unit |
|---|---|---|
| adopt | abandon and reacquire a held span in the same thread, then take/give one object | CPU ns per cycle |
| handoff | open spans, take one object each, exit the owner, queue a worker, adopt/give/close there | wall ns per object lifecycle; process CPU sums threads |

Adopt uses fixed and variable spans, batch 1. Handoff uses fixed spans with
batches 1/16 and variable spans with batch 16. Each span holds exactly one
object, at its first unit. The worker acquires client access through the queue,
then adopts spans and gives their objects locally. This includes provider
claims/returns and activation on every cycle; it is not just the adoption CAS
or steady-state object allocation. Low-level producer open no longer scans its owner list implicitly; selection
and collection are the heap caller's responsibility. Historical ownership
measurements retain the earlier behavior and identify their source revision.
Fixture/thread creation is excluded and payload remains untouched. The same
batch normalization and CPU mask rules as the earlier cases apply.

```sh
taskset -c 2 build/nano-benchmark/block_bench --benchmark_filter='block/adopt/'
taskset -c 2,3 build/nano-benchmark/block_bench --benchmark_filter='block/handoff/'
taskset -c 2 build/nano-benchmark/owner_probe
taskset -c 2 build/nano-benchmark/owner_probe --huge
```

The ownership probe uses an explicit owner record in one process/thread; actual
pthread exit is covered by GoogleTest. It spreads one small object per native
page, exits, posts returns while keeping one survivor, adopts and collects,
trims, then retypes the root for one large variable allocation. It uses the same
residency/fault reporting as `block_probe`. Trim before adoption cannot reclaim
those pages: posted returns have not yet released their span's page claim.
[Recorded results](../measurements/2026-09-07-owner/README.md) include comparisons
with the preceding commit and fresh-process probe repetitions.

## Size-based heap

`heap_bench` uses the internal size allocation and pointer-only free API. Names
end in `size/batch/touch`; mixed/phase use a placeholder size of zero. Each
iteration is an allocation/free pair, including pointer storage, selection,
routing, refill, and maintenance. Touch mode writes one byte per native page
and the final requested byte, not every payload byte. Roots stay retained.
Heap/array setup, worker creation, final root counting, and destruction are
outside timing; first allocation/registration and refills happen inside it.
Warmup and repeated loops make these steady-state measurements, not cold latency.

| Pattern | Work |
|---|---|
| local | batch allocations of one requested size, then pointer returns |
| refill | 2,048-B objects in batches of 64, 512, or 4,096, exercising many spans |
| mixed | cycle sizes 16/80/176/2,048/2,176/8,193/65,537 within each batch |
| phase | cycle those sizes between batches |
| remote | persistent worker returns each batch; wall time includes the handoff |
| detach | release the current thread record after every batch; next batch re-registers |

`roots` counts payload roots after each run, exposing capacity growth. It does
not measure RSS. CPU nanoseconds per pair are used locally; remote runs use
wall nanoseconds and also report total process CPU time. Detach does not time
pthread creation/termination. Real thread exit is covered by GoogleTest.

```sh
taskset -c 2 build/nano-benchmark/heap_bench --benchmark_filter='heap/(local|refill|mixed|phase|detach)/'
taskset -c 2,3 build/nano-benchmark/heap_bench --benchmark_filter='heap/remote/'
build/nano-benchmark/heap_probe
build/nano-benchmark/heap_probe --huge
```

`heap_probe` fills a 2-MiB root through real 2,048-byte requests, first without
payload touches, then touches every native page and frees all objects. It reuses
the root for one 2-MiB object, detaches, explicitly trims, and refills. Metadata
residency includes the guarded thread-record group along with root/directory
metadata. It excludes libc's TSD storage and the 16-byte TLS cache. Unlike older
probes, heap stage fault deltas also include the warmed `/proc/self/maps` parsing
used to find the thread-group mapping's size. Payload RSS and AnonHugePages
still describe just the payload mapping, not whole-process memory.
[Recorded results](../measurements/2026-09-07-heap/README.md) include the retention
failure found in the first refill policy and the same-code-size correction.

## Retention budgets

`heap/retention/size/batch/touch/budget` uses the same C heap workload with
explicit collection after every batch. Both sizes touch a total of 2 MiB:
1,024 allocations of 2,048 B, or one 2-MiB allocation. Budgets are 0, 64 KiB,
512 KiB, 1 MiB, and 2 MiB. Timing includes collection, discard, metadata
activation, and subsequent payload refaults. `retained_bytes` reports charged
reusable payload capacity after the loop; it is not measured RSS. Times are
per pair, so multiply the small-object result by 1,024 to compare burst cost.

```sh
taskset -c 2 build/nano-benchmark/heap_bench --benchmark_filter='heap/retention/'
build/nano-benchmark/heap_probe --retain 1048576
build/nano-benchmark/heap_probe --retain 1048576 --huge
```

The heap probe now holds one 2,048-B survivor during collection, reports its
pinned native page separately from the retained-free page count, then returns
it before retyping the whole root. Metadata residency still includes the thread
record group. The shared probe CSV adds `retained_free_pages`; this accounts
potentially resident payload, not actual application touches. Limits apply only
after spans return their backing. Individual small-span returns may retain
metadata slice fragments until a larger return or explicit trim.

[Results and reproduction](../measurements/2026-09-07-retention/README.md) include
a snapshot patch for the uncommitted prior stage and before/after measurements
using the identical prior heap driver, compiled against each core. New retention
cases use the extended driver separately, avoiding its extra branch in the
comparison. The existing page-provider driver is unchanged.

## Allocation operations

`heap_bench --benchmark_filter='api/'` runs calloc, aligned allocation, and
realloc through the explicit heap. Arguments are initial requested bytes,
batch count, operation argument, and touch flag. The operation argument is
alignment for aligned allocation, replacement size for realloc, and unused
for calloc. Timing is per complete allocation/free sequence, including resize
when present. A touch flag of one writes every requested input byte: calloc
then returns dirty objects for the next iteration, and realloc copies initialized
input. Fitting and moving resize cases are paired at capacity boundaries on a
4-KiB host. Setup and teardown are outside timing; backing is retained and THP
advice is disabled.

The [API measurement](../measurements/2026-09-07-api/README.md) compares the
preceding commit against this core using the identical earlier heap driver.
The separate API cases use the extended driver. Source, compiled size, raw
repetitions, and reproduction commands are recorded together.
