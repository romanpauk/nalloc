# nalloc

Nano Allocator is an experimental high-performance C allocator built around
fixed virtual-address geometry, out-of-band metadata, thread-owned allocation,
metadata-only frees, and prepare/consume/transition epochs. Production code is
portable C17; the planned C++17 layer is intentionally narrow and allocation
free outside the isolated throwing `operator new` adapter.

The current Linux checkpoint builds `libnalloc.so` and interposes the ordinary
malloc family for controlled preload measurements. Small allocation consumes a
bounded slot cache from an owner-local small slab. Every larger request treats
native pages as variable slots in one shared owner-local active container;
medium and large remain policy routes only, selecting 1 MiB and 16 MiB default
targets when the shared cursor exhausts. Repeated allocation advances one
compact TLS cursor and publishes one exact external slot-range descriptor.
Same-owner operations are non-atomic; a remote free performs one release bitmap
OR in a separate metadata cache line and never touches the payload page.
Fallible extent claim, VM commitment, container publication, and reclamation
remain out-of-line transitions. The former ordinary-chunk medium, fixed-cell,
and direct exact-extent allocation lifecycles have been removed.

The earlier exact-page-range and isolated-chunk medium allocators, run-head
records, registry return queue, and fixed-stride span prototype have been
removed from all production, test, and benchmark targets. Their documents and
raw benchmark files remain historical design evidence only. Current mechanism contracts live
in [slab.md](docs/implementation/slab.md) and
[medium-slots.md](docs/implementation/medium-slots.md).

Start with:

- [Architecture](docs/architecture.md)
- [Implementation roadmap](docs/roadmap.md)
- [Development rules](AGENTS.md)

Configure, build, and test the development preset with:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

Additional presets cover `sanitize`, `tsan`, `benchmark`, `experiment-sanitize`,
and `tidy`. GoogleTest and Google Benchmark are pinned and fetched only when
their targets are enabled. The `format`, `check`, `environment-report`,
`size-report`, and `assembly-report` targets provide quality and measurement
tooling.

Build and run the separate-process Release workload with either allocator:

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target nalloc nalloc_preload_workload
build/benchmark/benchmarks/nalloc_preload_workload
LD_PRELOAD="$PWD/build/benchmark/libnalloc.so" \
  build/benchmark/benchmarks/nalloc_preload_workload \
  local-lifo 64 10000000 1 1
tools/run-preload-comparison.sh \
  --quick --case small-lifo-batch1 \
  --output "/tmp/nalloc-preload-smoke-$$.txt"
```

The workload supports FIFO/LIFO local allocation, page-touching, mixed
lifetimes, producer/consumer remote frees, and 1..64 independent threads over
prepared single or mixed sizes. The driver runs identical fresh child processes
against the system allocator, nalloc, and discovered jemalloc, mimalloc, and
TCMalloc installations. `--quick` is an orchestration smoke test, never a
latency result; `--pair-budget` bounds diagnostic runs while preserving case
shape. The complete command, output schema, ceilings, and measurement rules are
in [preload-comparison.md](docs/implementation/preload-comparison.md).
Performance numbers are accepted only from optimized, unsanitized builds with
the environment and raw output recorded under `benchmark-results/`.

Architecture probes use the `experiment` preset. Recorded reports live under
[docs/experiments](docs/experiments/), and focused production decisions live
under [docs/implementation](docs/implementation/).

The design remains a benchmarkable hypothesis, not a general performance
claim. It must demonstrate state-of-the-art throughput together with compact
code/metadata and a dense resident payload working set.
