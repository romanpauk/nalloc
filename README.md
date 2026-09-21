# nalloc

A small C17 allocator for Linux: 844 lines of source (715 in `heap.c`), 9.2 KiB
of code in the preload library. It is meant to be faster than jemalloc, tcmalloc
and mimalloc on the workloads in `benchmarks/`, with comparable resident memory,
at a fraction of their code. It serves the whole malloc family, and its own
[heap API](src/heap.h) has first-class heaps.

One reservation of address space is cut into 64-KiB blocks. Threads own spans of
blocks, each holding slots of one size class; frees from other threads post to the
span; a per-thread stack recycles the newest slots of each class. Read the
[design](DESIGN.md) for the structure, its limits and the evidence.

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

Requires Linux, CMake 3.25+, Ninja, Clang, clang-format, clang-tidy, and GNU/LLVM
size. The shared library uses full link-time optimization by default; the linker
must support Clang LTO (LLVMgold or LLD). `-DNALLOC_LTO=OFF` builds without it.
The core targets 64-bit C17 with lock-free 64-bit atomics. GoogleTest 1.17.0 and
optional Google Benchmark 1.9.5 are fetched with pinned archive hashes; see the
[test guide](tests/README.md).

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --build --preset dev --target check
```

`format` applies clang-format; `check` checks formatting, runs clang-tidy against
the compilation database, and reports size. `size-report` also runs in normal
builds: source lines per module, growth from HEAD when Git is available, and
compiled sections including TLS. There are no hard size limits. Review each
addition against its functionality and opportunities to share or remove code.
Separate `sanitize` (ASan/UBSan) and `tsan` presets use the same configure/build/
test commands. Instrumented builds are correctness checks, never performance
evidence.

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
requires the expected library. See the [benchmark guide](benchmarks/README.md).

## History

`measurements/` records every study. Those dated before 2026-09-21 measure the
layered design that this one replaced (a range engine, a lock-free page provider,
span descriptors, thread ownership and a heap on top: 2,295 lines); the
[2026-09-21 studies](measurements/2026-09-21-recycle/README.md) end with its final
form and the [redesign](measurements/2026-09-21-redesign/README.md) shows why it
was replaced: the same speed and resident memory in a third of the code. The
former sources are in the Git history before that commit. `benchmark-results/`
and old build artifacts belong to an earlier allocator; presets use `build/nano-*`.
