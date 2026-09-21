# nalloc

A minimal C allocator design built around one range engine: fixed slots take
one unit; variable allocations take a run. Metadata stays outside payload, and
retained pages can be reused across allocation shapes.

Read the [design proposal](DESIGN.md). The Linux implementation includes
size selection, calloc/realloc, aligned allocation, pointer-only returns, and
automatic thread exit/adoption. `libnalloc.so` exposes the malloc family for
startup `LD_PRELOAD`; it shares the internal [heap API](src/heap.h).
Metadata is guarded and activated lazily; payload and span metadata can be
retained or explicitly trimmed. The provider supports optional THP advice.
A configurable budget limits reusable payload backing; it prefers retained
pages and discards excess before publishing them free. The preload library
currently uses default unlimited retention and disables THP advice. Fork repair
and configurable preload retention/THP policy remain to be implemented.
Existing `benchmark-results/` and old build artifacts belong to the
previous allocator; new presets use `build/nano-*`.

Requires CMake 3.25+, Ninja, Clang, clang-format, clang-tidy, and GNU/LLVM size.
The shared library uses full link-time optimization by default; the linker must
support Clang LTO (LLVMgold or LLD). `-DNALLOC_LTO=OFF` builds without it.
The kernel targets 64-bit C17 with lock-free 64-bit atomics; the VM probe is Linux
only. Native GoogleTest cases compile as C++20 with Clang and call the C17 core,
including in Release. GoogleTest 1.17.0 and optional Google Benchmark 1.9.5 are fetched with pinned archive hashes. See the
[test guide](tests/README.md) for discovery, filtering, and the C boundary.

Comparison executables call standard allocation functions and do not link
nalloc. Select the allocator through the environment, including for GoogleTest:

```sh
cmake --preset benchmark
cmake --build --preset benchmark
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_test
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_bench --benchmark_filter='allocation/local/'
LD_PRELOAD=/lib64/libjemalloc.so.2 \
  ALLOCATOR_EXPECT_LIBRARY=/lib64/libjemalloc.so.2 \
  build/nano-benchmark/malloc_bench --benchmark_filter='allocation/local/'
env -u LD_PRELOAD -u ALLOCATOR_EXPECT_LIBRARY build/nano-benchmark/malloc_probe
```

Use library paths available on your machine. Each program checks the actual
providers of malloc/free/calloc/realloc; `ALLOCATOR_EXPECT_LIBRARY` additionally
requires the expected library. See the [preload results](measurements/2026-09-07-preload/README.md)
for compatibility findings, timing, and process RSS/fault measurements.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --build --preset dev --target check

cmake --preset release
cmake --build --preset release
ctest --preset release
build/nano-release/reuse_probe
build/nano-release/pages_probe
build/nano-release/pages_probe --huge
build/nano-release/block_probe
build/nano-release/block_probe --huge
build/nano-release/owner_probe
build/nano-release/heap_probe
```

For a C-only library build without either fetched dependency:

```sh
cmake -S . -B build/nano-library -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DBUILD_TESTING=OFF -DNALLOC_BUILD_BENCHMARKS=OFF
cmake --build build/nano-library
```

`format` applies clang-format; `check` checks formatting, runs clang-tidy against
the compilation database, and reports size. `size-report` also runs in normal
builds: source lines per module, growth from HEAD when Git is available, and
compiled sections including TLS. There are no hard size limits. Review each
addition against its functionality and opportunities to share or remove code.
Separate `sanitize` (ASan/UBSan) and `tsan`
presets use the same configure/build/test commands. Instrumented builds are
correctness checks, never performance evidence.

To build and check the Google Benchmark workloads:

```sh
cmake --preset benchmark
cmake --build --preset benchmark
ctest --preset benchmark
cmake --build --preset benchmark --target check
taskset -c 2 build/nano-benchmark/range_bench --benchmark_filter='run/fixed/'
taskset -c 2 build/nano-benchmark/pages_bench --benchmark_filter='threads:1$'
taskset -c 2 build/nano-benchmark/block_bench --benchmark_filter='block/local/'
taskset -c 2 build/nano-benchmark/heap_bench --benchmark_filter='heap/(local|refill)/'
```

Choose available CPUs on your host. See [benchmark instructions](benchmarks/README.md)
for variable, fragmented, and remote-return cases and their timing units. The
[search measurement](measurements/2026-09-07-search/README.md) records the initial
kernel against the bitmap hint and one-unit specialization. This measures span
bookkeeping, not a complete heap allocator or comparative RSS.

The [provider measurement](measurements/2026-09-07-provider/README.md) adds
shared page-run timings, per-mapping RSS, payload/metadata residency, and faults
across size changes and explicit trim with a live survivor. THP results report
actual backing from Linux smaps, not just successful advice.

The [span integration measurement](measurements/2026-09-07-block/README.md)
adds actual pointer operations, directory collision costs, and metadata
activation/trim faults. The [ownership measurement](measurements/2026-09-07-owner/README.md)
extends this with exit/adoption, cross-thread handoff, and reuse after exit.
The [heap measurement](measurements/2026-09-07-heap/README.md) adds size-based
allocation, thread registration, and mixed/refill/phase workloads. It records
zero faults while retyping retained small allocations into a large allocation,
including the new guarded thread records in metadata residency.
The [retention measurement](measurements/2026-09-07-retention/README.md) adds
budget/refault curves and the cost of retained-page accounting.
The [allocation API measurement](measurements/2026-09-07-api/README.md) adds
zeroing, resizing, alignment, and their cost on the existing heap workloads.
Size is tracked as an engineering cost, without an arbitrary ceiling.
The [fast-path investigation](measurements/2026-09-07-fastpath/README.md)
profiles the preload path and measures the cost of module boundaries and
inlined setup code using unchanged standard-API workloads.
The [small-allocation and lookup measurement](measurements/2026-09-07-hits/README.md)
adds a constant-geometry allocation path and a root hint in existing thread
metadata, with rolling-lifetime and cross-thread preload benchmarks.
The [fixed-span summary measurement](measurements/2026-09-07-summary/README.md)
reuses the scan-hint field for a non-full-word bitmap, eliminating word scans
for small fixed spans while retaining the shared range operations.
The [free-path measurement](measurements/2026-09-07-free/README.md) separates
cached free dispatch from fallback lookup and removes redundant live counters
from both allocation modes, using the occupancy maps for retirement checks.
The [routing geometry measurement](measurements/2026-09-08-geometry/README.md)
caches the native-page shift and metadata-slice size in existing root padding.
Bounds checks and routing share the page index, reducing generated code without
growing metadata. The preload benchmarks now include non-power-of-two classes.
The [ownership and allocation-hit measurement](measurements/2026-09-08-ownership/README.md)
adds local returns to every span owned by the calling thread, an exhausted
default context that initializes on the slow path, and medium variable-span hits
before backing calculations. The shared range engine and metadata sizes remain.
The [collection and range measurement](measurements/2026-09-08-runs/README.md)
adds advisory polling of remote returns and direct single-word variable claims.
It also compares the old allocator through the same public drivers and records
its slot caches, cursor allocation, page reuse, and huge-page policy differences.
The [cache and cursor experiments](measurements/2026-09-08-cursors/README.md)
test compact versions of those mechanisms. Their large-reuse gains come with
regressions elsewhere, so the allocator keeps the preceding implementation;
the prototypes, instruction counts and complete measurements are retained.
The [fixed-span geometry study](measurements/2026-09-08-spans/README.md)
compares one, two and four pages per span. Larger spans improve mixed throughput
but increase pinning and some rolling costs, so the default remains one page.
`malloc_probe --sparse` measures cross-size reuse while scattered survivors stay
live, through the same standard API and preload selection.
The [direct-routing comparison](measurements/2026-09-08-return-cache/README.md)
replaces per-page descriptor indices with direct pointers. This shortens lookup
and reduces compiled code, with a measured increase in control metadata. It also
records rejected return caches, threaded variability and allocation/free profiles.
The [allocation-entry experiments](measurements/2026-09-08-entry/README.md)
compare TLS process contexts and direct returns after proven bitmap hits.
Reduced instruction counts do not produce a consistent timing improvement;
that study kept its preceding implementation, with added lifecycle tests.
The [local bitmap fast-path study](measurements/2026-09-08-small/README.md)
removes the shared heap lookup from local allocation hits, passes the known
bitmap address to the shared range operation, and simplifies cached free lookup.
It measures every small class through LD_PRELOAD and records the remaining
refill cost and rejected shortcuts.
The [exhaustion and geometry study](measurements/2026-09-08-refill/README.md)
passes known state into shared refill code and restricts span geometries to
shift/multiply slot recovery. Prepared geometry fits in the existing descriptor;
all malloc size classes remain available.
The [bitmap and refill simplification](measurements/2026-09-08-minimal/README.md)
removes the stored occupancy-map pointer, shares retirement after an emptiness
proof, and skips abandonment scans when the heap has nothing to adopt. The
last check uses one per-heap count; local allocation/free hits do not access it.

The [reusable-span study](measurements/2026-09-08-ready/README.md) adds per-class
availability queues, cached class and TLS-address ownership, and a summary wide
enough for every heap fixed span. Fixed refill selects a reusable span without
an owner scan; local returns only update queue links on a full-to-nonfull
transition. It records LIFO/FIFO regressions, the retained geometry-based policy,
instruction counts, metadata growth, and the remaining gap to jemalloc.

The [single-word bitmap study](measurements/2026-09-08-word/README.md) stores
free bits directly in the descriptor for fixed spans with at most 64 slots.
It removes their external occupancy-word accesses, shares queue unlinking with
a cheaper known-head entry, and checks maintenance with a countdown. The study
records the size/latency tradeoff for larger bitmaps without growing metadata.

The [allocation hit-state study](measurements/2026-09-08-hit-state/README.md)
tests eliminating a redundant success branch and caching the bitmap-word index.
Neither change is retained: their small gains do not outweigh the measured
regressions. The study preserves the timing, instruction and code-size evidence.

The [routing-cache study](measurements/2026-09-08-route-cache/README.md)
caches immutable root bounds, route-table pointer and page shift directly in
TLS, while reloading the current page route on every hit. It compares identical
library copies to calibrate timing variation, repeats hardware counters, and
records the code-size and residency cost of the shorter free dispatch.

The [queue-transition study](measurements/2026-09-08-queue-transition/README.md)
tests skipping checks already proved by local free and avoiding repeated queue
head loads. These changes reduce instructions and rolling-workload cycles, but
batch and resize timing regressions prevent retaining them. The allocator keeps
those checks; the prototypes and repeated comparisons remain.

The [bottleneck study](measurements/2026-09-08-bottlenecks/README.md) combines
cycle profiles with transition counts. Directly selecting a newly reusable
one- or two-slot span avoids the common enqueue/pop round trip and reduces
rolling 2-KiB cycles by 22%, with seven added core lines and no metadata growth.
The 24-class batch aggregate and RSS are essentially unchanged; tiny-object
bitmap hits remain a separate bottleneck.

The [per-class word-cache study](measurements/2026-09-08-class-word/README.md)
tests keeping the selected authoritative bitmap word in each class's state.
Neither version is retained: avoiding summary selection adds other hit/refill
costs, and the smaller cache's rolling benefit does not offset its regressions.

The [small-class profile](measurements/2026-09-08-small-profile/README.md)
measures all 24 classes, traces ordinary malloc/free instructions, and tests
allocation-entry and current-return changes in isolation. It identifies the
multiword bitmap cost and default-entry opportunity, while recording the
regressions that prevent retaining those diagnostic changes.

The [default-entry study](measurements/2026-09-08-default-entry/README.md)
preserves the sole process-heap context throughout small aligned allocation,
allowing LTO to remove explicit-heap selection from the malloc-family hit.
A shared fixed helper and separate larger-size entry keep logarithmic
classification off tiny requests, with no metadata growth.

The [current allocator comparison](measurements/2026-09-08-allocators/README.md)
measures the retained library against jemalloc, mimalloc, gperftools TCMalloc
and glibc through the same preload drivers. It covers all 24 small classes,
rolling and larger workloads, code size, and dense/sparse RSS and faults.

The [word-descriptor experiment](measurements/2026-09-08-word-descriptor/README.md)
replaces per-class span selection with direct authoritative bitmap words.
Six variants improve tiny allocations but leave the full small-class timing
aggregate essentially unchanged, with rolling regressions and higher RSS.
They remain isolated experiments; the production allocator is unchanged.

Retention is explicit and opt-in: `na_heap_retain(&heap, bytes)` configures it
while allocator calls are quiescent; the default retains all backing.
`na_heap_collect(&heap)` releases this thread's empty spans and drains abandoned
returns without registering a free-only thread. The budget counts potentially
resident reusable payload, excluding live spans, metadata, and platform costs.
`build/nano-benchmark/heap_probe --retain 1048576` measures a 1-MiB budget.
