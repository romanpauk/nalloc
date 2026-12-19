# nalloc

[![ci](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml)
[![fuzz](https://github.com/romanpauk/nalloc/actions/workflows/fuzz.yml/badge.svg?branch=master)](https://github.com/romanpauk/nalloc/actions/workflows/fuzz.yml)
[![coverage](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/romanpauk/nalloc/badges/coverage.json)](https://github.com/romanpauk/nalloc/actions/workflows/ci.yml)

nalloc is a C17 memory allocator for Linux. It implements the malloc ABI for
symbol interposition through `LD_PRELOAD`, and a C API for explicit heaps. Its
targets are higher throughput than jemalloc, tcmalloc and mimalloc on the
[benchmarks](docs/benchmarks.md), comparable resident set size (RSS), and a
fraction of their code size.

## Quick start

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

[Building nalloc](docs/building.md) lists the requirements and the other
presets.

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
