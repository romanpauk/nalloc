# Building nalloc

## Requirements

- Linux on a 64-bit machine with lock-free 64-bit atomics. Configuration
  fails on other systems.
- CMake 3.25 or newer, and Ninja.
- GCC or Clang, with both the C and the C++ compiler. The allocator is C17;
  the tests and benchmarks are C++20.
- clang-format and clang-tidy. Configuration fails without them.
- `size` from GNU binutils, or `llvm-size`.
- A linker that supports the compiler's link-time optimization: LLVMgold or
  LLD for Clang, or the GNU linker plugin for GCC. Set `NALLOC_LTO=OFF` to
  build without it.
- Git and network access during configuration. The build fetches
  [ntest](https://github.com/romanpauk/ntest) for the tests and, for the
  benchmarks, [nbench](https://github.com/romanpauk/nbench), mimalloc and
  jemalloc.

## Presets

[CMakePresets.json](../CMakePresets.json) defines five presets. Each has a
configure, a build and a test preset of the same name, and builds into
`build/nano-<preset>/`.

| Preset | Build type | Purpose |
|---|---|---|
| `dev` | Debug | Development and the quality checks. |
| `release` | Release | The library to use, and the tests in an optimized build. |
| `benchmark` | Release | `release` plus the benchmarks (`NALLOC_BUILD_BENCHMARKS=ON`). |
| `sanitize` | Debug | AddressSanitizer and UndefinedBehaviorSanitizer. |
| `tsan` | Debug | ThreadSanitizer. |

The presets use Clang. To use GCC, override the compilers when you
configure:

```sh
cmake --preset dev -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
```

A typical development cycle:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --build --preset dev --target check
```

## What the build produces

| File | Target | Contents |
|---|---|---|
| `libnalloc.so` | `nalloc` | The preload library, which provides the malloc ABI. |
| `libnalloc_core.a` | `nalloc_core` | The allocator with the API in [src/heap.h](../src/heap.h). |
| `heap_test`, `malloc_test` | | The tests. See [Testing nalloc](testing.md). |
| `malloc_probe`, `pressure_probe`, `thread_probe` | | Probes of memory use. See [Benchmarks](benchmarks.md). |
| `nalloc_bench` | | The benchmark cases, with `NALLOC_BUILD_BENCHMARKS=ON`. |

`libnalloc.so` is compiled from the same sources as `libnalloc_core.a`, with
full link-time optimization by default, and exports only the functions in
[src/preload.map](../src/preload.map).

## Options

| Option | Default | Description |
|---|---|---|
| `NALLOC_LTO` | `ON` | Build `libnalloc.so` with full link-time optimization. |
| `NALLOC_BUILD_BENCHMARKS` | `OFF` | Fetch nbench, build `nalloc_bench`, and build mimalloc and jemalloc from source for comparison. |
| `NALLOC_SANITIZER` | empty | `address` for AddressSanitizer and UndefinedBehaviorSanitizer, or `thread` for ThreadSanitizer. |
| `BUILD_TESTING` | `ON` | Fetch ntest and build the tests and probes. |
| `CMAKE_C_COMPILER`, `CMAKE_CXX_COMPILER` | `clang`, `clang++` | The compilers. The tests require GCC or Clang. |
| `NALLOC_FORMAT`, `NALLOC_TIDY`, `NALLOC_SIZE` | found on `PATH` | The clang-format, clang-tidy and size programs. |
| `FETCHCONTENT_SOURCE_DIR_NTEST`, `FETCHCONTENT_SOURCE_DIR_NBENCH` | unset | Use a local checkout of ntest or nbench instead of the commit that [CMakeLists.txt](../CMakeLists.txt) names. |

## Formatting, checks and size

These targets keep the code consistent:

| Target | What it does |
|---|---|
| `format` | Formats the sources with clang-format. |
| `check` | Checks the formatting, runs clang-tidy on every source file using the compilation database, and runs `size-report`. |
| `size-report` | Reports the size of the code. It runs in every build. |

`size-report` prints:

- the physical lines of each module in `src/`, and the change from `HEAD`
  when the tree is a Git checkout;
- the line totals of `tests/`, `experiments/`, `benchmarks/` and the build
  files;
- the sections of `libnalloc_core.a` and `libnalloc.so`, including
  thread-local storage, and the total size of their `.text`.

## Sanitizer builds

The `sanitize` and `tsan` presets use the same configure, build and test
commands as `dev`:

```sh
cmake --preset tsan
cmake --build --preset tsan
ctest --preset tsan
```

They build the allocator and `heap_test` with instrumentation. They do not
build `libnalloc.so` or the programs that preload it, because the sanitizer
runtimes replace `malloc` themselves. Instrumented builds check correctness
only. Never use them to measure performance.

## Choosing the allocator for a program

The test, probe and benchmark programs other than `heap_test` call the
standard allocation functions and do not link nalloc. The environment
chooses the allocator:

| Variable | Effect |
|---|---|
| `LD_PRELOAD` | The allocator library to load. Unset, the program uses the system allocator. |
| `ALLOCATOR_EXPECT_LIBRARY` | The library that must provide the allocation functions. |

`malloc_test`, `malloc_probe` and `nalloc_bench` check at startup which
library provides `malloc`, `free`, `calloc` and `realloc`, and print it. They
fail if the four come from different libraries, or, with
`ALLOCATOR_EXPECT_LIBRARY` set, from a library other than the expected one.
This catches a preload that did not take effect.

```sh
cmake --preset benchmark
cmake --build --preset benchmark

# The preload tests under nalloc
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  ALLOCATOR_EXPECT_LIBRARY="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/malloc_test

# Some benchmark cases under nalloc, then under jemalloc
LD_PRELOAD="$PWD/build/nano-benchmark/libnalloc.so" \
  build/nano-benchmark/nalloc_bench --filter 'allocation/local/'
LD_PRELOAD=/lib64/libjemalloc.so.2 \
  ALLOCATOR_EXPECT_LIBRARY=/lib64/libjemalloc.so.2 \
  build/nano-benchmark/nalloc_bench --filter 'allocation/local/'

# The footprint probe under the system allocator
env -u LD_PRELOAD -u ALLOCATOR_EXPECT_LIBRARY build/nano-benchmark/malloc_probe
```

Use the library paths that exist on your machine. [Benchmarks](benchmarks.md)
describes how `nbench` runs every case under every allocator and writes a
report.

## Source tree

- `src/`: the allocator. [heap.h](../src/heap.h) is the API, and
  `heap.c`, `pool.c`, `region.c`, `stack.c`, `class.h` and `internal.h`
  implement it. [preload.c](../src/preload.c) is the malloc ABI of
  `libnalloc.so`, exported through `preload.map`.
- `tests/`: ntest cases for the API and for the preload library.
- `benchmarks/`: the benchmark cases, the nbench configuration and the
  inputs of the real programs.
- `experiments/`: the probes and the duplicate check, which run under any
  allocator through `LD_PRELOAD`.
