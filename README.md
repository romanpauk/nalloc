# nalloc

A minimal C allocator design built around one range engine: fixed slots take
one unit; variable allocations take a run. Metadata stays outside payload, and
retained pages can be reused across allocation shapes.

Read the [design proposal](DESIGN.md). This repository currently contains an
executable kernel experiment, **not a malloc replacement**. The shared backing
provider, thread lifecycle, public ABI, and comparative benchmarks remain to be
implemented. Existing `benchmark-results/` and old build artifacts belong to the
previous allocator; new presets use `build/nano-*`.

Requires CMake 3.25+, Ninja, Clang, clang-format, clang-tidy, and GNU/LLVM size.
The kernel targets 64-bit C17 with lock-free 64-bit atomics; the VM probe is Linux
only. Tests are plain C and remain enabled in Release. Optional benchmarks need
a C++17 compiler; Google Benchmark 1.9.5 is fetched with a pinned archive hash.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --build --preset dev --target check

cmake --preset release
cmake --build --preset release
ctest --preset release
build/nano-release/reuse_probe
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
```

Choose available CPUs on your host. See [benchmark instructions](benchmarks/README.md)
for variable, fragmented, and remote-return cases and their timing units. The
[search measurement](measurements/2026-09-07-search/README.md) records the initial
kernel against the bitmap hint and one-unit specialization. This measures span
bookkeeping, not a complete heap allocator or comparative RSS.
