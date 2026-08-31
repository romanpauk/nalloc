# Preload allocator comparison harness

Status: implemented workload and process-isolated comparison driver; broad
Release measurements remain to be recorded, updated 2026-08-30

## Change contract

Mechanism and policy owner:

- `nalloc_preload_workload` owns deterministic request preparation, the timed
  allocation/free loops, thread handoff, and process-local metric snapshots.
- `tools/run-preload-comparison.sh` owns allocator discovery, one child process
  per sample, the fixed comparison matrix, repetitions, affinity masks, and raw
  report capture. It never loads a compared allocator into the driver process.
- Workload selection and the matrix are measurement policy. They do not change
  allocator mechanisms or production thresholds.

Mutation and cache-line ownership:

- Local modes use a stack-resident pointer array owned by the executing thread.
- Each thread-local worker owns its pointer array and one cache-line-isolated
  setup/result record. The main thread reads checksums only after
  `pthread_join`.
- Remote-free uses four cache-line-aligned single-producer/single-consumer
  lanes. The producer exclusively writes a lane's pointer array, count, and
  failure value before publishing `FULL`; the consumer reads them after the
  acquire and exclusively frees the objects before publishing `EMPTY`.
- The lane state is deliberately shared. Release publication and acquire
  consumption make lane contents visible in both directions. Release/acquire
  launch and failure flags cover process setup and error propagation. Atomics
  are checked to be lock-free before either threaded workload starts.
- The harness adds no allocator metadata and never places allocator state in
  an allocation. Touch modes write payload only as explicit application work;
  bookkeeping modes do not inspect payload bytes.

Input dimensions and ceilings:

- A batch contains 1..1,024 live pointers and a cyclic request list contains
  1..16 sizes. Each request is 1 byte..1 GiB.
- Thread-local mode accepts 1..64 workers. Remote-free has exactly one producer
  and one consumer and four in-flight lanes.
- Checked arithmetic rejects more than 16 GiB of simultaneously live requested
  bytes and rejects a rounds-times-pairs overflow.
- On a 64-bit target the fixed configuration is 10,456 bytes and a worker's
  maximum pointer array is 8 KiB. One aligned remote lane is 8,256 bytes, so
  all four consume 33,024 stack bytes. The maximum 64 isolated thread setup/
  result records consume another 4 KiB on the launching stack. Compile-time
  assertions freeze those sizes and alignments. No workload support allocation
  is made through the malloc API being measured.
- Warmup defaults to at least 1,048,576 pairs, capped by 1 GiB of aggregate
  requested bytes. `NALLOC_BENCHMARK_WARMUP_PAIRS` and
  `NALLOC_BENCHMARK_WARMUP_BYTES` replace those positive budgets for smoke
  tests. Ceiling division and every aggregate byte/pair calculation avoid
  unsigned wraparound.

Common-path atomics, locks, OS calls, and payload accesses:

- Configuration parsing, size-list expansion, churn-index construction,
  `pthread_create`, per-worker registration/preparation, warmup, RSS sampling,
  and fault snapshots are outside the timed interval.
- The pre-interval RSS read precedes its `getrusage` snapshot, while the
  post-interval `getrusage` snapshot precedes its RSS read. Clock/vDSO state is
  touched before the first fault snapshot. Concurrent workers remain parked at
  a final barrier until both the end timestamp and post-interval fault snapshot
  are complete, so thread-exit cleanup cannot enter the measured fault delta.
- Local FIFO/LIFO loops contain only the configured malloc calls, a null check,
  prepared pointer stores/checksum work, and free calls. Touch variants also
  write one byte in every OS page spanned by the requested payload.
- Thread-local timing includes one start and one completion barrier for the
  complete phase, not one synchronization per allocation.
- Before concurrent warmup, the main thread releases workers one at a time.
  Each performs and frees one request for every distinct configured size, then
  publishes readiness on its own isolated line. This moves registration and
  first slab/range acquisition out of the steady-state scaling workload and
  avoids mistaking a bounded simultaneous-first-use policy for repeated-path
  scaling. Startup contention needs a separate workload.
- Remote timing deliberately includes SPSC lane acquire/release and backpressure
  because those are part of the producer/consumer workload. It does not include
  thread creation or warmup. The workload itself performs no payload access on
  the consumer/free side.
- Metric collection uses `clock_gettime`, `getrusage`, and `/proc/self/statm`
  only outside the timed loop. Allocator VM calls and page faults caused by the
  allocation calls remain part of the measurement.

Worst-case time and footprint:

- Local and remote work is linear in `rounds * batch`; thread-local work is
  linear in that product times the worker count. Mixed-lifetime work is linear
  in the precomputed three-quarter churn set. There is no growing-prefix or
  nested search over independent collections.
- Request and churn arrays are fixed-size configuration storage. Thread count,
  remote lanes, and pointer arrays have the ceilings above. The change adds no
  production TLS, mapped metadata, or `libnalloc.so` text.
- The workload executable intentionally shares phase implementations instead of
  generating a per-size or per-allocator body. Every allocator runs the exact
  same child binary.

Publication, failure atomicity, and rollback owner:

- Arguments and aggregate limits are validated before any measured operation.
  A request list is expanded to one prepared size per slot and mixed-lifetime
  churn slots are prepared once.
- A failed local allocation frees the already acquired prefix. A failed
  remote allocation publishes its partial lane; the consumer frees that exact
  prefix before both threads leave the phase. Thread creation failure releases
  already-created workers through per-worker setup-failure publication and
  joins them. A failed sequential worker preparation releases later workers,
  stops successful workers before warmup, and joins the complete set.
- A report file must not already exist. A failed/timed-out child is recorded
  with allocator, case, repetition, status, and output; the driver then fails
  instead of treating an incomplete matrix as a result.

Focused evidence:

- CTest smoke cases cover mixed request lists, FIFO and LIFO order, explicit
  payload touching, mixed lifetimes, four-thread local use, remote handoff, and
  actual nalloc-preloaded remote and eight-thread local children.
- Release comparisons must use the `benchmark` preset. `--quick` validates
  orchestration only and is never latency evidence.
- Shared-state changes require a TSan workload run. Compiler warnings,
  clang-format, dependency-aware clang-tidy, and shell syntax checks cover the
  infrastructure itself.

The initial WSL2 AArch64 report records the eight CTest cases, ASan+UBSan and
TSan runs, optimized hot-loop assembly, the 8,604-byte workload `.text`, all 38
system/nalloc quick-matrix children, and jemalloc/mimalloc discovery. These are
structural and functional checks, not accepted latency results. See
[`2026-08-29-preload-comparison-harness-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-preload-comparison-harness-wsl2-aarch64.txt).

## Prepared workload model

The command line is:

```text
nalloc_preload_workload [MODE] [SIZES] [ROUNDS] [BATCH] [THREADS]
```

`SIZES` is a comma-separated list expanded cyclically across the batch before
warmup. The old `[SIZE] [ROUNDS] [BATCH]` form remains a `local-fifo`
compatibility form.

| Mode | Repeated phase | Intended question |
|---|---|---|
| `local-fifo` | allocate a batch, free oldest first | non-LIFO returns, refill, and rollover |
| `local-lifo` | allocate a batch, free newest first | active-cursor rewind and batch-one cost |
| `local-fifo-touch` | FIFO plus one write per spanned payload page | allocation faults and resident payload cost |
| `local-lifo-touch` | LIFO plus page writes | rewind behavior with physically backed payload |
| `remote-free` | producer allocates, consumer frees through four lanes | cross-thread return and contention |
| `thread-local` | 1..64 independent FIFO workers | allocator scaling without application sharing |
| `mixed-lifetime` | retain every fourth object, replace the other three quarters | density, lifetime mixing, RSS, and retained state |
| `phase-change-touch` | touched phase A, release, then touched phase B | one-way handoff, refaults, and cleanup RSS |
| `phase-cycle-touch` | alternate touched A/B batches | reciprocal handoff, reuse floor, and refault stability |

Preparation is intentionally separate from consumption. Mode selection, input
checking, size-list expansion, mixed-lifetime slot selection, and phase function
selection happen before timing. A repeated loop does not parse, classify the
workload structure, or repair its pointer list after successful calls. The
malloc implementation still receives every requested size; that classification
is the allocator operation under test.

## Output contract

One successful child emits one key-value line. `pairs` counts a successful
allocation and its corresponding free/replacement as one pair; `ns_per_pair`
therefore is not single-call latency. The line contains:

- workload geometry: mode, size count/range, batch, threads, rounds, prepared
  warmup rounds, maximum live requested bytes, and measured pairs;
- time: complete phase nanoseconds and nanoseconds per pair;
- measured-interval minor and major fault deltas from `getrusage`;
- current RSS from `/proc/self/statm` at initial, pre-timed/post-warmup,
  post-timed, and post-cleanup points;
- process-lifetime `ru_maxrss` and an address-derived checksum that prevents
  dead-call elimination.

RSS may be zero when `/proc/self/statm` is unavailable. `ru_maxrss` is a
process-lifetime high-water mark, not a timed-interval delta. A generic preload
workload cannot safely discard arbitrary allocator payload pages to test whether
another allocator stores headers there; doing so could destroy that allocator's
metadata. Nalloc's no-payload-access free invariant remains covered by its
protected/cold-payload tests. Hardware counters, committed/retained allocator
state, and cache-to-cache events require platform tooling or allocator-specific
diagnostics around the child.

## Comparison driver

Build the optimized unsanitized artifacts, then run for example:

```sh
cmake --preset benchmark
cmake --build --preset benchmark
tools/run-preload-comparison.sh \
  --single-cpu 0 \
  --cpu-list 0-7 \
  --output benchmark-results/YYYY-MM-DD-preload-comparison.txt
```

The driver always compares the system allocator and the selected
`libnalloc.so`. It discovers jemalloc, mimalloc, and TCMalloc through the Linux
dynamic-loader cache and records each unavailable allocator explicitly.
`--allocator NAME=PATH` adds a pinned external build. Each sample is a fresh
child with either no `LD_PRELOAD` or exactly the selected library. Repetitions
are interleaved by allocator within a case to reduce monotonic thermal drift.
`--single-cpu` pins every one-thread child to one CPU; `--cpu-list` supplies the
affinity mask for remote-free and thread-scaling children. Supplying only one
of them intentionally leaves the other category unbound.

The fixed matrix covers batch-one and batch FIFO/LIFO small paths, the small
cutover, a mixed upper-small batch, batch-one touched 2-KiB and 32-KiB shapes,
mixed medium slot sizes, page-backed medium reuse, large cutover and 2-MiB
requests, page-backed 2-MiB reuse, touched upper-small-to-small and
upper-small-to-medium phase changes, sparse lifetimes,
small/medium/large remote frees, and 2/4/8-thread local scaling. `--case NAME`
selects focused rows. `--quick` reduces every selected row to eight rounds, one
repetition, and a smaller warmup solely for build/driver validation.
`--pair-budget N` instead derives a positive round count near `N` total pairs
while preserving the row's batch, size, free order, and thread count. This is
useful for bounded diagnostic sessions; the exact resulting `pairs` remains in
every child line. `--warmup-pairs` and `--warmup-bytes` override the two warmup
ceilings for focused diagnostics. Quick and pair-budget modes are mutually
exclusive.

A report records the exact command for every child, git state, host/libc data,
allocator paths and hashes, affinity mask, warmup budgets, skipped competitors,
and unmodified child output. Accepted comparisons still require a quiet host,
an appropriate CPU set, repeated medians and variability analysis, current
competitor versions, THP/page-size state, and raw counter output when making a
counter claim. A broad win remains a hypothesis until the complete matrix and
physical-working-set evidence support it.

## Initial bounded diagnostic

A battery-bounded, three-repetition Release run pinned one-thread cases to CPU
0 and threaded cases to CPUs 0--7. It used approximately 500,000 measured pairs
per row and the former 1,000-ppm small-shape policy. WSL2 variability was high,
so the medians below identify work rather than establish an accepted ranking.

| Case | Nalloc median ns/pair | Best other median | Direction |
|---|---:|---:|---:|
| 64-byte LIFO, batch 1 | 28.65 | mimalloc 27.27 | 5% behind |
| 64-byte LIFO, batch 64 | 23.99 | jemalloc 27.01 | 11% ahead |
| 64-byte FIFO, batch 64 | 23.47 | jemalloc 32.54 | 28% ahead |
| 2-KiB FIFO, batch 64 | 53.68 | jemalloc 32.29 | 66% behind |
| 32-KiB FIFO, batch 32 | 108.42 | system 69.64 | 56% behind |
| remote 64-byte free | 26.99 | jemalloc 51.56 | 48% ahead |
| remote 32-KiB free | 351.91 | jemalloc 265.68 | 33% behind |
| thread-local 64 byte, 2 threads | 5.33 | jemalloc 8.40 | 37% ahead |
| thread-local 64 byte, 4 threads | 2.91 | jemalloc 4.27 | 32% ahead |
| thread-local 64 byte, 8 threads | 2.73 | jemalloc 3.07 | 11% ahead |

The two local upper-small losses correlate with repeated exhaustion of 12-slot
and one-slot slabs and led to the wider generated capacity policy in
[small-shape-capacity.md](small-shape-capacity.md). The remote-medium loss is
not explained by that local-only result and remains the next focused hot-path
comparison. Raw commands and all samples are in
[`2026-08-29-preload-bounded-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-preload-bounded-diagnostic-wsl2-aarch64.txt).

The corrected snapshot/barrier ordering was also used for the accepted focused
64-byte remote-return result. Five interleaved two-million-pair samples gave
medians of 13.794 ns for nalloc, 83.752 ns for jemalloc, 191.849 ns for the
system allocator, and 216.220 ns for mimalloc. Every nalloc sample reported zero
timed faults and flat timed RSS. This workload-specific WSL2 result, its broad
run variation, and raw RSS values are recorded in
[`2026-08-30-small-remote-poll-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-remote-poll-wsl2-aarch64.txt).

## Baseline complete Release matrix

A subsequent plugged-in run executed the complete 22-case matrix with five
fresh processes per allocator and case. One-thread cases were pinned to CPU 0;
threaded cases used CPUs 0--7. The harness used its full workload-specific
round counts and a warmup ceiling of 1,048,576 pairs or 1 GiB requested bytes.
The system allocator, nalloc, jemalloc, and mimalloc completed every sample;
TCMalloc was not installed. Lower median nanoseconds per allocation/free pair
is better.

| Case | nalloc | Best other | Relative result |
|---|---:|---:|---:|
| 64-byte LIFO, batch 1 | 3.696 | mimalloc 5.064 | 1.37x faster |
| 64-byte LIFO, batch 64 | 3.804 | jemalloc 3.348 | 13.6% slower |
| 64-byte FIFO, batch 64 | 3.792 | jemalloc 3.337 | 13.6% slower |
| mixed-small FIFO | 6.224 | jemalloc 5.823 | 6.9% slower |
| 2-KiB FIFO, batch 64 | 4.150 | jemalloc 3.843 | 8.0% slower |
| 2-KiB touched LIFO, batch 1 | 3.766 | jemalloc 9.185 | 2.44x faster |
| 32-KiB FIFO, batch 32 | 8.871 | system 12.168 | 1.37x faster |
| 32-KiB touched LIFO, batch 1 | 4.523 | system 12.037 | 2.66x faster |
| mixed medium FIFO | 42.635 | jemalloc 110.890 | 2.60x faster |
| mixed touched medium FIFO | 181.934 | jemalloc 228.516 | 1.26x faster |
| just-over-1-MiB LIFO, batch 1 | 5.035 | mimalloc 9.631 | 1.91x faster |
| just-over-1-MiB FIFO, batch 8 | 26.158 | jemalloc 109.575 | 4.19x faster |
| 2-MiB FIFO, batch 4 | 34.297 | jemalloc 85.413 | 2.49x faster |
| touched 2-MiB LIFO, batch 4 | 1,460.841 | jemalloc 1,507.227 | 1.03x faster |
| mixed-lifetime small | 7.166 | jemalloc 12.389 | 1.73x faster |
| mixed-lifetime page slots | 121.310 | jemalloc 174.729 | 1.44x faster |
| remote 64 byte | 8.792 | mimalloc 145.883 | 16.59x faster |
| remote 32 KiB | 101.004 | jemalloc 452.545 | 4.48x faster |
| remote just over 1 MiB | 92.894 | jemalloc 753.208 | 8.11x faster |
| thread-local 64 byte, 2 threads | 2.090 | jemalloc 3.303 | 1.58x faster |
| thread-local 64 byte, 4 threads | 1.146 | jemalloc 1.847 | 1.61x faster |
| thread-local 64 byte, 8 threads | 0.756 | jemalloc 1.199 | 1.59x faster |

Nalloc has the lowest median in 18 of 22 rows. Its four losses are one narrow
family: owner-local batched small allocation, where jemalloc leads by 6.9% to
13.6%. Batch-one, page-touching, mixed-lifetime, every medium/large row,
remote return, and 2/4/8-thread scaling favor nalloc in this matrix. This is a
synthetic WSL2 result, not a general application ranking.

Nalloc reports zero timed minor faults and flat timed RSS in 20 rows. Remote
medium records a median 42 faults and 192-KiB RSS growth; remote large records
32 faults and 128-KiB growth. Those two rows still lead the best comparison
allocator by 4.48x and 8.11x, but the post-warmup state growth is a separate
working-set defect. The next performance work is therefore split: reduce the
small owner-local batch refill dependency cost, and give variable-page remote
reuse the same stable bounded-working-set property already established for
small slabs.

All commands, allocator hashes, five-sample ranges, RSS snapshots, page-fault
deltas, and same-session environment details are in
[`2026-08-30-preload-full-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-preload-full-comparison-wsl2-aarch64.txt).

## Small-loss resolution

The four losses shared a transition pattern rather than a size-class or VM
problem: the owner repeatedly extracted bounded byte-ID batches from long
contiguous backing bits. The selected representation keeps the original
21-byte local-return cache and uses the remaining two bytes for one contiguous
slot sequence. Allocation advances the sequence until exhaustion; only a first
sequence shorter than four enters the bounded fragmented-ID fallback. A
registered return-lane miss also enters the already-published page-descriptor
route directly instead of repeating the process-ready and ownership boundary.
Both changes remain metadata-only and owner-local on their normal paths.

The same complete matrix was rerun with five fresh processes per allocator and
case. The final nalloc DSO has the lowest median in all 22 rows. The former
losses are:

| Case | Final nalloc | Best other | Final lead | Baseline nalloc |
|---|---:|---:|---:|---:|
| 64-byte LIFO, batch 64 | 3.735 | jemalloc 4.039 | 7.5% | 3.804 |
| 64-byte FIFO, batch 64 | 3.438 | jemalloc 3.864 | 11.0% | 3.792 |
| mixed-small FIFO | 6.526 | jemalloc 6.862 | 4.9% | 6.224 |
| 2-KiB FIFO, batch 64 | 3.897 | jemalloc 4.576 | 14.8% | 4.150 |

The two complete matrices are separate measurement sessions, so the baseline
column is context rather than a paired speedup. An exact 11-repetition A/B
against the untouched starting DSO measures improvements of 10.0%, 14.7%,
5.2%, and 13.7% for those rows. It also measures a 9.5% improvement for
mixed-lifetime small, 2.6% for touched 2-KiB batch-1, and a 1.1% regression for
64-byte batch-1 within the observed run spread. TCMalloc remained unavailable.

Every final nalloc local row reports zero timed faults and flat timed RSS.
Remote small also remains flat. Remote medium has 15--55 timed minor faults and
60--220 KiB RSS growth; two of five remote-large samples have 32 faults and
128 KiB growth while three remain flat. Nalloc still leads the best available
alternative by 4.37x and 8.16x in those rows, but eliminating that intermittent
post-warmup materialization remains a separate working-set task.

Raw commands, hashes, samples, RSS, and fault deltas are in
[`2026-08-30-small-slots-final-ab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-slots-final-ab-wsl2-aarch64.txt)
and
[`2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt).

## Portable phase-change checkpoint

The comparison matrix now also makes retained-memory transitions visible
without requiring a pressure source. A 16-MiB touched 32-KiB phase followed by
one 512-object touched phase records elapsed allocation/free time, current RSS,
faults, and cleanup RSS for every allocator. Linux `/proc` is measurement
plumbing only; no production policy consumes it.

For the 32-KiB to 64-byte case, exact release-one-before-grow gives nalloc a
9.375-ns/pair median, ahead of jemalloc's 13.086, system malloc's 13.867, and
mimalloc's 14.648. Nalloc's RSS stays flat during the second phase and is
slightly below jemalloc, but system and mimalloc release the old physical pages
and therefore remain about 15.6 MiB smaller after cleanup. For 32 KiB to 128
KiB, the pre-policy baseline gives nalloc 23,876 ns/pair versus jemalloc's
21,981 and leaves both near 85 MiB; system and mimalloc finish near 3 MiB.
These two rows separate the next work cleanly: logical recycle-before-grow is
fast enough, while backend-neutral physical retention at a later preparation
boundary remains necessary. See
[`2026-08-31-small-release-one-final-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-release-one-final-wsl2-aarch64.txt)
and
[`2026-08-31-portable-phase-change-baseline-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-phase-change-baseline-wsl2-aarch64.txt).

## Portable density and phase-retention result

The selected medium policy uses one 2-MiB container geometry. The first
container now receives best-effort avoid-huge advice before payload first
touch; later containers receive prefer-huge advice. This keeps sparse touched
128-KiB RSS near 1.9 MiB instead of
the unconditional-THP experiment's 3.8 MiB while preserving the sustained
benefit:

| Case | nalloc median | Best other median | nalloc RSS | Closest comparable RSS |
|---|---:|---:|---:|---:|
| 128-KiB batch 1 | 4.831 ns | mimalloc 10.127 ns | 1,772 KiB | mimalloc 1,364 KiB |
| touched 128-KiB batch 1 | 41.989 ns | mimalloc 41.606 ns | 1,896 KiB | mimalloc 1,488 KiB |
| mixed touched medium | 172.717 ns | jemalloc 229.383 ns | 5,368 KiB | jemalloc 5,280 KiB |

The touched batch-one difference from mimalloc is 0.383 ns and within the
same-host run spread; nalloc does not claim a lead for that row. It retains the
lowest instruction-only batch-one median and the clear mixed-workload lead.

At the first variable-container transition, a portable owner-only policy now
retires proved-empty small slabs and decommits only complete retained 2-MiB
chunks before preparing medium backing. In 11 fresh small-to-medium phase
processes, nalloc records a 7.877-us/pair median, 681 minor faults, and
68,384-KiB median peak RSS. Jemalloc records 23.127 us, 16,530 faults, and
84,884 KiB; system malloc and mimalloc record 26.445/28.397 us and
68,784/68,936 KiB. Nalloc therefore wins both median elapsed time and useful-
phase peak RSS in this specific workload. Its post-free RSS remains about
68.4 MiB because empty medium containers are retained; system and mimalloc
return to roughly 3.1/3.3 MiB. That cleanup-retention gap still requires an
explicit purge or a later portable scheduling policy and is not hidden by the
peak result.

The 11 nalloc samples span 3.981--32.325 us despite an invariant fault count,
showing WSL2 transparent-huge-page latency variability. Raw commands and every
sample are in
[`2026-08-31-portable-density-and-phase-final-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-density-and-phase-final-wsl2-aarch64.txt),
[`2026-08-31-portable-phase-reclaim-11x-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-phase-reclaim-11x-wsl2-aarch64.txt),
and the rejected target experiments beside them. Final mechanism gates and
GCC/Clang footprint are in
[`2026-08-31-portable-density-phase-mechanism-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-density-phase-mechanism-wsl2-aarch64.txt).

## Variable-container FIFO reuse result

A reverse-phase extension exposed a mechanism defect before another retention
policy was added. Sixteen warmup rounds of 512 touched 128-KiB allocations
should reuse the same 2-MiB containers, but the bounded ordering repeatedly
placed containers consumed in the current round before older empty containers.
Nalloc's RSS before the following small phase consequently reached 903,800
KiB. An owner-only head/tail FIFO queue now appends deactivated and inspected
containers in O(1), while inspection remains capped at four.

In the same five-repetition reverse-phase workload, nalloc RSS before timing
falls to 69,880 KiB and cleanup RSS falls from 920,764 to 86,844 KiB. The timed
32-KiB phase still records 4,241 minor faults and a 6,471-ns/pair median because
it first-touches 16 MiB of small-region payload. System and mimalloc take eight
faults on this host, consistent with 2-MiB fault granularity. Avoiding that gap
requires an explicit pre-touch commit/huge-page policy tradeoff; it is not
attributed to variable-container search.

The direct non-touching 128-KiB FIFO case measures the repeated mechanism after
warmup:

| Allocator | Median ns/pair | Timed minor faults |
|---|---:|---:|
| nalloc | 14.619 | 0 |
| jemalloc | 115.778 | 0 |
| system | 1,634.184 | 65,536 |
| mimalloc | 1,634.988 | 65,536 |

These are separate-process WSL2 AArch64 results for this exact synthetic
workload, not a general ranking. Raw commands, hashes, all samples, RSS, and
faults are in
[`2026-08-31-medium-128k-fifo-queue-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-medium-128k-fifo-queue-comparison-wsl2-aarch64.txt)
and
[`2026-08-31-portable-variable-fifo-queue-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-variable-fifo-queue-wsl2-aarch64.txt).

## Portable variable-to-small handoff

A small consume miss now invokes one bounded owner-only variable-container
pass before preparing another small slab. The pass inspects at most four FIFO
entries, drains at most 4,096 pages of external return metadata, preserves one
reuse container, and retires/decommits other proved-empty containers through
the existing exact transaction. It never runs from `free`, touches no payload,
and adds no persistent allocator state. The preserved container is selected by
successful huge-page preference rather than queue age because allocation
searches may rotate the FIFO.

The first medium container receives portable best-effort `AVOID_HUGE` advice;
later medium containers receive `PREFER_HUGE`. On the measured Linux host this
creates an explicit sparse VMA boundary before any payload first touch and
prevents later protection/commit changes from merging that reuse floor into the
dense advised range. Unsupported or failed advice remains a successful
allocation and does not create a backing assumption.

The selected five-repetition WSL2 AArch64 results are:

| Case / allocator | Median ns/pair | Timed minor faults | Cleanup RSS |
|---|---:|---:|---:|
| touched 128-KiB batch 1 / nalloc | 41.117 | 0 | 1,908 KiB |
| alternating medium/small / nalloc | 1,164.142 | 248 | 21,304 KiB |
| alternating medium/small / system | 1,068.597 | 320 | 3,124 KiB |
| alternating medium/small / mimalloc | 1,084.515 | 320 | 3,280 KiB |
| alternating medium/small / jemalloc | 208.021 | 0 | 85,472 KiB |

Relative to the preceding nalloc handoff experiment, explicit sparse/dense VMA
policy reduces timed faults from 4,336 to 248 (-94.3%) and median time from
1,320.724 to 1,164.142 ns/pair (-11.9%). It preserves the sparse batch-one
working set, but does not yet beat system or mimalloc in the alternating case.
The one-way medium-to-small case still records 4,241 faults and a 5,909.604-
ns/pair median because the following 16-MiB small arena must be physically
first-touched. Small chunk preparation and commit/huge-page geometry are the
next focused tradeoff; retaining all medium payload, as jemalloc does in this
case, is not accepted as a low-RSS solution.

Raw commands, hashes, allocator discovery, every sample, RSS, and faults are in
[`2026-08-31-variable-small-vma-policy-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-small-vma-policy-comparison-wsl2-aarch64.txt).
Focused correctness, TSan, portability, assembly, cold benchmark, and footprint
evidence is in
[`2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt).

## Dense small-chunk first-touch result

The selected follow-up keeps the first owner small chunk sparse. Only after its
capacity is exhausted and the owner claims a second or later chunk does one
cold transaction commit the complete 2-MiB range, publish all external
descriptors `RETAINED`, and request huge-page preference before the first slab
or payload touch. It uses the chunk count and acquired entry already produced
by refill, adds no flag or pointer, and does not repeat geometry resolution
after the transaction returns the chunk's first page.

Five fresh WSL2 AArch64 GCC Release processes per allocator/case give:

| Case / allocator | Median ns/pair | Timed minor faults | Cleanup RSS |
|---|---:|---:|---:|
| touched 32-KiB batch 1 / nalloc | 5.054 | 0 | 1,816 KiB |
| touched 32-KiB batch 1 / system | 12.443 | 0 | 1,240 KiB |
| touched 32-KiB batch 1 / mimalloc | 13.117 | 0 | 1,396 KiB |
| touched 32-KiB batch 1 / jemalloc | 13.871 | 0 | 2,324 KiB |
| one-way medium-to-small / nalloc | 2,381.951 | 664 | 21,312 KiB |
| one-way medium-to-small / system | 445.139 | 8 | 3,124 KiB |
| one-way medium-to-small / mimalloc | 446.701 | 8 | 3,276 KiB |
| one-way medium-to-small / jemalloc | 228.135 | 36 | 68,556 KiB |
| alternating medium/small / nalloc | 1,078.165 | 248 | 21,304 KiB |
| alternating medium/small / system | 1,104.839 | 320 | 3,120 KiB |
| alternating medium/small / mimalloc | 1,096.855 | 320 | 3,276 KiB |
| alternating medium/small / jemalloc | 192.648 | 0 | 85,472 KiB |

Relative to the accepted handoff, nalloc's one-way transition is 59.7% faster
and has 84.3% fewer timed faults without material cleanup-RSS growth. The
alternating result now narrowly beats the measured system and mimalloc medians,
but jemalloc remains much faster by retaining about four times nalloc's cleanup
RSS. These are synthetic same-host results, not an allocator-wide ranking.
TCMalloc was unavailable. Raw hashes, commands, environment, samples, and RSS
are in
[`2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt).
