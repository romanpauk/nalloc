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

Retention is explicit and opt-in: `na_heap_retain(&heap, bytes)` configures it
while allocator calls are quiescent; the default retains all backing.
`na_heap_collect(&heap)` releases this thread's empty spans and drains abandoned
returns without registering a free-only thread. The budget counts potentially
resident reusable payload, excluding live spans, metadata, and platform costs.
`build/nano-benchmark/heap_probe --retain 1048576` measures a 1-MiB budget.
