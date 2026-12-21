# nalloc

[![ci](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml)
[![fuzz](https://github.com/romanpauk/nalloc/actions/workflows/fuzz.yml/badge.svg?branch=master)](https://github.com/romanpauk/nalloc/actions/workflows/fuzz.yml)
[![coverage](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/romanpauk/nalloc/badges/coverage.json)](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml)

nalloc is a portable C17 memory allocator. It runs on Linux, macOS, FreeBSD
and Windows ([tested platforms](#tested-platforms)). On Linux and FreeBSD it
implements the malloc ABI for symbol interposition through `LD_PRELOAD`, and
on every platform it has first-class explicit heaps: a program creates heaps
with their own size limits, allocates from them on any thread, and frees
everything in a heap at once. Its targets are higher throughput than jemalloc, tcmalloc
and mimalloc on the [benchmarks](docs/benchmarks.md), comparable resident set
size (RSS), and a fraction of their code size.

## Quick start

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

[Building nalloc](docs/building.md) lists the requirements and the other
presets.

## Tested platforms

CI builds and tests nalloc on these platforms. The macOS jobs run on manual
dispatch.

| Platform | Architectures | Compilers | Explicit heaps and process heap | `LD_PRELOAD` malloc replacement |
|---|---|---|---|---|
| Linux, Ubuntu 26.04 | x86_64, arm64 | GCC 14 and 15, Clang 20 and 22 | yes | yes |
| macOS 15 | arm64, x86_64 | Apple Clang | yes | no |
| FreeBSD 14.5 | x86_64 | the base system's Clang | yes | yes |
| Windows Server 2025 and Windows 11 | x86_64, arm64 | MSVC | yes | no |

[Building nalloc](docs/building.md#platforms) lists the presets and tests that
each platform runs.

## Explicit heaps

Include `<nalloc/nalloc.h>` and link the `nalloc_core` static library. Any
number of threads can use a heap, and a program can free it whole:

```c
nalloc_heap *heap = nalloc_heap_create(64 << 20); /* at most 64 MiB */
for (int round = 0; round < 1000; ++round) {
  char *buffer = nalloc_heap_alloc(heap, 4096);
  /* ... any number of allocations, frees and reallocs ... */
  nalloc_heap_reset(heap); /* frees every allocation of the round */
}
nalloc_heap_detach(heap);
nalloc_heap_destroy(heap);
```

A heap that is reset and used again costs far less than a new one: it keeps its
mapping, its metadata and the calling thread's registration, and its freed
pages stay resident for the retention delay. [Using
nalloc](docs/usage.md#the-explicit-heap-api) is the API reference.

## Design

A heap is a single reservation of virtual address space, partitioned into
64 KiB blocks. Each thread owns spans of blocks, and each span holds slots of
one size class. A thread reuses its most recently freed slots first (LIFO).
A remote free, a free by a thread other than the span's owner, sets bits that
are posted to the span. [Architecture](docs/architecture.md) builds up the
structure one layer at a time and explains why each part is there.

## Documentation

- [Architecture](docs/architecture.md): the place to start. How nalloc is
  built and why, one layer at a time, and the common paths that result.
- [Using nalloc](docs/usage.md): `LD_PRELOAD` interposition, the heap size,
  the explicit heap API reference, page release, and limits.
- [Building nalloc](docs/building.md): requirements, CMake presets, options,
  the quality targets, and allocator selection for the test programs.
- [Testing nalloc](docs/testing.md): the test suites, their coverage, the
  sanitizer builds, and CI.
- [Benchmarks](docs/benchmarks.md): the benchmark cases, the probes, the
  application workloads, and A/B comparison of two builds.
- [Design](docs/design.md): the reference for the data structures, the
  rules of each operation, their edge cases, and the limits.
- [Design decisions](docs/decisions.md): the measured comparisons with the
  alternatives, and prior art.

## License

MIT. See [LICENSE](LICENSE).
