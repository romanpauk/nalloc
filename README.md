# nalloc

A small C17 allocator for Linux: 1,008 lines of source, 13.7 KB of code in the
preload library. It aims to be faster than jemalloc, tcmalloc and mimalloc on the
workloads in `benchmarks/`, with comparable resident memory, at a fraction of their
code. It serves the whole malloc family, and its own [heap API](src/heap.h) has
first-class heaps.

One reservation of address space is cut into 64-KiB blocks. Threads own spans of
blocks, each holding slots of one size class; frees from other threads post to the
span; a per-thread stack recycles the newest slots of each class. Read the
[design](DESIGN.md) for the structure, its limits and the evidence.

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

`NALLOC_HEAP_SIZE=64G` (bytes, or a K, M, G or T suffix; 1 MiB to 128 TiB) makes
the process heap exactly that size, a hard limit on what it hands out. Unset, it
reserves 256 GiB.

Requires Linux, CMake 3.25+, Ninja, GCC or Clang C/C++ compilers, clang-format,
clang-tidy, and GNU/LLVM size. The shared library uses full link-time
optimization by default; the linker must support the compiler's LTO (LLVMgold
or LLD for Clang, the GNU linker plugin for GCC). `-DNALLOC_LTO=OFF` builds
without it. The presets default to Clang; override `CMAKE_C_COMPILER` and
`CMAKE_CXX_COMPILER` to use GCC. The core targets 64-bit C17 with lock-free
64-bit atomics. ntest and, for
benchmarks, nbench are fetched at configure time; see the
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
nalloc. Select the allocator through the environment, including for the tests:

```sh
cmake --preset benchmark
cmake --build --preset benchmark
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_test
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/nalloc_bench --filter 'allocation/local/'
LD_PRELOAD=/lib64/libjemalloc.so.2 \
  ALLOCATOR_EXPECT_LIBRARY=/lib64/libjemalloc.so.2 \
  build/nano-benchmark/nalloc_bench --filter 'allocation/local/'
env -u LD_PRELOAD -u ALLOCATOR_EXPECT_LIBRARY build/nano-benchmark/malloc_probe
```

Use library paths available on your machine. Each program checks the actual
providers of malloc/free/calloc/realloc; `ALLOCATOR_EXPECT_LIBRARY` additionally
requires the expected library. [nbench](https://github.com/romanpauk/nbench)
(`nbench run`, configured by `benchmarks/nbench_conf.py`) runs every case under
every allocator and writes a report; see the
[benchmark guide](benchmarks/README.md).

## Layout

- `src/heap.h`: the API; `src/heap.c`, `pool.c`, `region.c`, `stack.c`,
  `class.h`, `internal.h`: the allocator; `src/preload.c`: the malloc
  ABI (`libnalloc.so`, exported through `src/preload.map`).
- `tests/`: ntest cases for the API and for the preload library.
- `benchmarks/`, `experiments/`: the public allocator benchmark driver and the
  footprint probe, which run against any allocator through `LD_PRELOAD`.
