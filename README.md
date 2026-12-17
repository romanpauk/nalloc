# nalloc

nalloc is a small C17 memory allocator for Linux that serves the malloc
family and its own API for explicit heaps. It aims to be faster than jemalloc,
tcmalloc and mimalloc on the [benchmarks](docs/benchmarks.md), with comparable
resident memory and a fraction of their code.

## Quick start

```sh
cmake --preset release
cmake --build --preset release
LD_PRELOAD="$PWD/build/nano-release/libnalloc.so" your-program
```

[Building nalloc](docs/building.md) lists the requirements and the other
presets.

## Design

A heap is one reservation of address space, divided into 64 KiB blocks.
Threads own spans of blocks with slots of one size class, reuse their newest
freed slots first, and receive frees from other threads as bits posted to the
span.

## Documentation

- [Using nalloc](docs/usage.md): preloading, the heap size, the explicit heap
  API, returning memory to the system, and limits.
- [Building nalloc](docs/building.md): requirements, presets, options, the
  quality targets, and running programs under a chosen allocator.
- [Testing nalloc](docs/testing.md): the test suites, what they cover, and
  the sanitizer builds.
- [Benchmarks](docs/benchmarks.md): the benchmark cases, the probes, the real
  programs, and how to compare two builds.
- [Design](docs/design.md): the structure of the allocator and how each
  operation works.
- [Design decisions](docs/decisions.md): why the design is the way it is, and
  what dropping each part would cost.

## License

MIT. See [LICENSE](LICENSE).
