# nalloc

A minimal C allocator design built around one range engine: fixed slots take
one unit; variable allocations take a run. Metadata stays outside payload, and
retained pages can be reused across allocation shapes.

Read the [design proposal](DESIGN.md). This repository currently contains a
range engine, a Linux shared page provider, and spans with pointer lookup and
explicit owner cleanup and adoption, **not a malloc replacement**. Metadata is
guarded and activated lazily; payload and span metadata can be retained or explicitly
trimmed. The provider supports optional THP advice. Automatic thread
registration, size selection, retention budget, public ABI, and comparative
benchmarks remain to be implemented.
Existing `benchmark-results/` and old build artifacts belong to the
previous allocator; new presets use `build/nano-*`.

Requires CMake 3.25+, Ninja, Clang, clang-format, clang-tidy, and GNU/LLVM size.
The kernel targets 64-bit C17 with lock-free 64-bit atomics; the VM probe is Linux
only. Native GoogleTest cases compile as C++20 with Clang and call the C17 core,
including in Release. GoogleTest 1.17.0 and optional Google Benchmark 1.9.5 are fetched with pinned archive hashes. See the
[test guide](tests/README.md) for discovery, filtering, and the C boundary.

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
```

For a C-only library build without either fetched dependency:

```sh
cmake -S . -B build/nano-library -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DBUILD_TESTING=OFF -DNALLOC_BUILD_BENCHMARKS=OFF
cmake --build build/nano-library
```

`format` applies clang-format; `check` checks formatting, runs clang-tidy against
the compilation database, and reports/enforces size. `size-report` also runs in
normal builds. Budgets: 1,200 core physical lines including headers/comments and
16 KiB of unsanitized Release .text. Separate `sanitize` (ASan/UBSan) and `tsan`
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
The core is 897 formatted lines and 6,432 bytes of optimized AArch64 `.text`,
within the unchanged budgets.
