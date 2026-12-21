# Building nalloc

## Requirements

- Linux, macOS or FreeBSD with lock-free 64-bit atomics, or Windows on x86_64
  with POPCNT or arm64.
- CMake 3.25 or newer, and Ninja.
- GCC or Clang on POSIX, or MSVC on Windows. The allocator is C17. MSVC uses
  `/experimental:c11atomics`.
- For the preload library, a linker with link-time optimization (LTO):
  LLVMgold or LLD for Clang, or the GNU LTO linker plugin for GCC. Set
  `NALLOC_LTO=OFF` to build without LTO.

A standalone build also requires clang-format, clang-tidy, and either GNU
`size` or `llvm-size`. Tests and benchmarks require a C++20 compiler and Git
with network access during configuration. Tests fetch
[ntest](https://github.com/romanpauk/ntest). Benchmarks fetch
[nbench](https://github.com/romanpauk/nbench) and build mimalloc and jemalloc.

## Platforms

| Platform | Explicit heaps and the process heap (`nallocheap`) | malloc replacement (`libnalloc.so`) | Huge-page advice | CI runner and compilers | CI presets |
|---|---|---|---|---|---|
| Linux, x86_64 and arm64 | yes | yes | yes | Ubuntu 26.04; GCC 14 and 15, Clang 20 and 22 | `dev`, `release`, `sanitize`, `tsan` |
| macOS, arm64 and x86_64 | yes | no | no | macOS 15; Apple Clang | `dev`, `release` |
| FreeBSD, x86_64 | yes | yes | no | FreeBSD 14.5 in a virtual machine; the base system's Clang | `dev`, `release` |
| Windows, x86_64 and arm64 | yes | no | no | MSVC on Windows Server 2025 (x86_64) and Windows 11 (arm64) | `dev`, `release`, `sanitize` |

The macOS jobs run when the CI workflow is dispatched manually.

Each CI tree is built and run with `ctest`. On Linux and FreeBSD that is
`heap_test`, `model_test` and the tests that preload `libnalloc.so`. On macOS
and Windows it is `heap_test` and `model_test`. These run on Linux only:

- the `tsan` preset;
- the `check` target (format, clang-tidy, size), on x86_64 with Clang 22 in the
  `dev` tree;
- the `fuzz` preset (libFuzzer, Clang 20 and 22 on both architectures) and the
  five-minute `long` model runs;
- the `coverage` preset and the `benchmark` preset's smoke test.

Where `libnalloc.so` is not built, neither are the programs that preload it
(`malloc_test` and the probes), and `ctest` runs `heap_test` and
`model_test`. On macOS and FreeBSD, `heap_test` skips the cases that read the
huge-page advice from `/proc`. Windows skips those cases and the cases that
use `fork`. The differences in behavior are listed in
[Using nalloc](usage.md#platforms).

## Presets

[CMakePresets.json](../CMakePresets.json) defines seven presets. Each name has
a configure, a build and a test preset, and uses the binary directory
`build/nano-<preset>/`.

| Preset | `CMAKE_BUILD_TYPE` | Purpose |
|---|---|---|
| `dev` | `Debug` | Development and the quality targets. |
| `release` | `Release` | The production library, and the tests in an optimized build. |
| `benchmark` | `Release` | `release` with `NALLOC_BUILD_BENCHMARKS=ON`. |
| `sanitize` | `Debug` | AddressSanitizer and UndefinedBehaviorSanitizer. |
| `tsan` | `Debug` | ThreadSanitizer. |
| `fuzz` | `Debug` | `model_fuzz` with libFuzzer, AddressSanitizer and UndefinedBehaviorSanitizer (Clang only). |
| `coverage` | `Debug` | `dev` with source-based coverage (Clang only). |

The presets set Clang as the compiler. To build with GCC, override the
compilers at the configure step:

```sh
cmake --preset dev -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
```

On Windows, run from an x64 or ARM64 Developer Command Prompt for MSVC
with the LLVM tools, CMake and Ninja on `PATH`:

```bat
cmake --preset release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
cmake --build --preset release
ctest --preset release
```

The development cycle:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
cmake --build --preset dev --target check
```

## Adding nalloc to a CMake project

```cmake
add_subdirectory(path/to/nalloc)
target_link_libraries(your_program PRIVATE nallocheap)
```

Use `nallocheap` for the heap API in `<nalloc/nalloc.h>`, or `nalloc` for
allocator replacement on Linux, FreeBSD, and Windows. An embedded project
builds the libraries it uses by default and skips nalloc's tests, benchmarks,
quality tools, and size report. The parent project controls its own tests.

## Installing nalloc

```sh
cmake --preset release -DBUILD_TESTING=OFF
cmake --build --preset release
cmake --install build/nano-release --prefix /path/to/prefix
```

The install includes the public header and the static heap library on all
platforms, plus `libnalloc.so` where available. To use the installed package,
add the prefix to `CMAKE_PREFIX_PATH` and call `find_package(nalloc CONFIG
REQUIRED)`. Link `nalloc::nallocheap` for the heap API or `nalloc::nalloc` for the
Linux and FreeBSD replacement. Use `add_subdirectory()` for the Windows
replacement. An embedding project can set `NALLOC_INSTALL=ON` to include
nalloc's install rules in its own install.

## Linking the malloc replacement on Windows

Link the CMake target `nalloc` into each MSVC executable or DLL that should
use nalloc for `malloc`, `calloc`, `realloc`, `free`, and C++ `new` and `delete`.

```cmake
add_subdirectory(path/to/nalloc)
add_executable(your_program main.cpp)
target_link_libraries(your_program PRIVATE nalloc)
```

The target follows the consumer's `MSVC_RUNTIME_LIBRARY`. With `/MD` or `/MDd`,
deploy `nalloc.dll` or `nalloc-debug.dll` beside the executable, respectively.
Executables and DLLs that link the same nalloc DLL share one allocator and can
free each other's nalloc allocations.

With `/MT` (`MSVC_RUNTIME_LIBRARY MultiThreaded`), the allocator is linked into
each executable or DLL and each module owns its allocations. Use the same CRT
setting for all objects linked into a module. For a build that uses the static
CRT in Debug, select `/MT`; the `/MTd` debug heap is unsupported.

Use the deallocator specified by a library or system API for memory it returns.
With the DLL CRT, functions such as `_strdup` and `_aligned_offset_malloc` still
allocate in the CRT and the replacement routes their pointers back to the CRT.
Use `_aligned_free` for `_aligned_malloc` family allocations. CRT debug heap
tracking applies to allocations made through the CRT's debug allocation APIs.
The replacement is available in builds without sanitizers.

## Build outputs

| File | Target | Contents |
|---|---|---|
| `libnalloc.so` | `nalloc` | The preload library, which implements the malloc ABI. Linux and FreeBSD only. |
| Object files | `nalloc` | The link-in malloc replacement for MSVC targets using `/MT`. Windows only. |
| `nalloc.dll` or `nalloc-debug.dll` | `nalloc` | The shared malloc replacement for MSVC targets using `/MD` or `/MDd`. Windows only. |
| `libnallocheap.a` or `nallocheap.lib` | `nallocheap` | The allocator with the API in [include/nalloc/nalloc.h](../include/nalloc/nalloc.h). |
| `heap_test`, `malloc_test` | | The test programs. See [Testing nalloc](testing.md). |
| `malloc_probe`, `pressure_probe`, `thread_probe`, `floor_probe` | | Memory-footprint probes. See [Benchmarks](benchmarks.md). |
| `nalloc_bench` | | The benchmark cases, with `NALLOC_BUILD_BENCHMARKS=ON`. |

`libnalloc.so` is compiled from the same sources as `libnallocheap.a`, with
full LTO by default. The version script
[src/preload.map](../src/preload.map) limits its exported symbols to the
malloc ABI.

## Options

| Option | Default | Description |
|---|---|---|
| `NALLOC_INSTALL` | `ON` standalone, `OFF` when embedded | Install the public header, libraries and CMake package. |
| `NALLOC_LTO` | `ON` | Build `libnalloc.so` with full LTO (`-flto`). |
| `NALLOC_BUILD_BENCHMARKS` | `OFF` | Fetch nbench, build `nalloc_bench`, and build mimalloc and jemalloc from source for comparison. |
| `NALLOC_SANITIZER` | empty | `address` for AddressSanitizer and UndefinedBehaviorSanitizer, or `thread` for ThreadSanitizer. |
| `BUILD_TESTING` | `ON` standalone | Fetch ntest and build the tests and probes in a standalone build. |
| `CMAKE_C_COMPILER`, `CMAKE_CXX_COMPILER` | `clang`, `clang++` | The compilers. The tests use GCC, Clang or MSVC. |
| `NALLOC_FORMAT`, `NALLOC_TIDY`, `NALLOC_SIZE` | found on `PATH` | Paths of the clang-format, clang-tidy and size executables. |
| `FETCHCONTENT_SOURCE_DIR_NTEST`, `FETCHCONTENT_SOURCE_DIR_NBENCH` | unset | A local source tree of ntest or nbench, used instead of the commit pinned in [CMakeLists.txt](../CMakeLists.txt). |

## Formatting, checks and size

| Target | Action |
|---|---|
| `format` | Formats the sources in place with clang-format. |
| `check` | Verifies the formatting, runs clang-tidy on every source file with the compilation database (`compile_commands.json`), and runs `size-report`. |
| `size-report` | Reports the code size. It is part of the default build (`ALL`). |

`size-report` prints:

- the physical line count of each module in `src/`, and the difference from
  `HEAD` when the source tree is a Git work tree;
- the line totals of `tests/`, `experiments/`, `benchmarks/` and the build
  files;
- the sections of `libnallocheap.a` and `libnalloc.so`, including the
  thread-local storage sections, and the total size of their `.text`.

## Sanitizer builds

The `sanitize` and `tsan` presets use the same configure, build and test
commands as `dev`:

```sh
cmake --preset tsan
cmake --build --preset tsan
ctest --preset tsan
```

They build the allocator and `heap_test` with sanitizer instrumentation.
They do not build `libnalloc.so` or the programs that preload it, because
the sanitizer runtime interposes `malloc` itself, and a preloaded
`libnalloc.so` would conflict with it. On Windows, the `sanitize` preset
enables AddressSanitizer with MSVC. Instrumented builds are
correctness checks only.

## Random testing, fuzzing and coverage

`model_test` (tests/model.cc) drives the heap API from random bytes and checks
every result against a model of the live blocks, with threads, pressure and
thread churn. `ctest` runs it on fixed seeds in every preset; the `long`
configuration runs it for five minutes:

```sh
ctest --preset dev -C long -L long
```

The `fuzz` preset builds the same tester as a libFuzzer target. Seeds come from
`model_test --write-seeds DIR`:

```sh
cmake --preset fuzz
cmake --build --preset fuzz
build/nano-fuzz/model_test --write-seeds build/scratch/seeds
build/nano-fuzz/model_fuzz -max_total_time=300 build/scratch/corpus build/scratch/seeds
```

The `coverage` preset counts which lines of `src/` the tests run:

```sh
cmake --preset coverage
cmake --build --preset coverage
LLVM_PROFILE_FILE="$PWD/build/scratch/cov/%p-%m.profraw" ctest --preset coverage
llvm-profdata merge -o build/scratch/cov.profdata build/scratch/cov/*.profraw
llvm-cov report build/nano-coverage/heap_test -object build/nano-coverage/model_test \
  -instr-profile build/scratch/cov.profdata "$PWD/src/"
```

## Selecting the allocator for a program

The test, probe and benchmark programs other than `heap_test` call the
standard allocation functions and do not link nalloc. The environment
selects the allocator:

| Variable | Effect |
|---|---|
| `LD_PRELOAD` | The allocator library to interpose. If unset, the program uses the system allocator. |
| `ALLOCATOR_EXPECT_LIBRARY` | The library that must provide the allocation functions. |

At startup, `malloc_test`, `malloc_probe` and `nalloc_bench` resolve which
library provides `malloc`, `free`, `calloc` and `realloc`, and print it.
They fail if the four symbols resolve to different libraries, or, with
`ALLOCATOR_EXPECT_LIBRARY` set, to a library other than the expected one.
The check detects a preload that did not take effect.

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

The library paths depend on the distribution. [Benchmarks](benchmarks.md)
describes how `nbench` runs every case under every allocator and writes a
report.

## Source tree

- `include/nalloc/`: the public header.
  [nalloc.h](../include/nalloc/nalloc.h) declares the API.
- `src/`: the allocator. `heap.c`, `pool.c`, `region.c`, `stack.c`,
  `class.h` and `internal.h` implement the API.
  [preload.c](../src/preload.c) implements the malloc ABI of
  `libnalloc.so`, exported through the version script `preload.map`.
- `tests/`: ntest cases for the API and for the preload library.
- `benchmarks/`: the benchmark cases, the nbench configuration and the
  inputs of the application workloads.
- `experiments/`: the probes and the duplicate check, which run under any
  allocator through `LD_PRELOAD`.
