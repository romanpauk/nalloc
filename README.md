# nalloc

Nano Allocator is an experimental high-performance C allocator built around
fixed virtual-address geometry, out-of-band metadata, thread-owned allocation,
metadata-only frees, and prepare/consume/transition epochs. Production code is
portable C17; the planned C++17 layer is intentionally narrow and allocation
free outside the isolated throwing `operator new` adapter.

The current Linux checkpoint builds `libnalloc.so` and interposes the ordinary
malloc family for controlled preload measurements. Small allocation consumes a
prepared slot batch from an owner-local slab. Medium allocation treats native
pages as variable units in the same unit-slab contract: one prepared isolated
chunk serves mixed medium sizes until its remaining range is insufficient.
Same-owner operations are non-atomic; a remote small or medium free performs
one release bitmap OR in a separate metadata cache line and never touches the
payload page. Large allocation uses the same variable-page-run consumer over a
larger prepared backing container. Repeated allocation advances one compact TLS
page cursor and publishes one exact external run-start descriptor; remote free
is one isolated bitmap OR. Fallible extent claim, VM commitment, container
publication, and reclamation remain out-of-line transitions. The former
fixed-cell and direct exact-extent allocation lifecycles have been removed.

The earlier exact-page-run medium allocator, run-head records, registry return
queue, and fixed-stride prepared-span prototype have been removed from all
production, test, and benchmark targets. Their documents and raw benchmark
files remain historical design evidence only. Current mechanism contracts live
in [unit-slab.md](docs/implementation/unit-slab.md) and
[prepared-medium-range.md](docs/implementation/prepared-medium-range.md).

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
  build/benchmark/benchmarks/nalloc_preload_workload
LD_PRELOAD="$PWD/build/benchmark/libnalloc.so" \
  build/benchmark/benchmarks/nalloc_preload_workload 64 4883 1024
```

The optional workload arguments are request size, measured rounds, and live
batch size (1..1,024). Performance numbers are accepted only from optimized,
unsanitized builds with the environment and raw output recorded under
`benchmark-results/`.

Architecture probes use the `experiment` preset. Recorded reports live under
[docs/experiments](docs/experiments/), and focused production decisions live
under [docs/implementation](docs/implementation/).

The design remains a benchmarkable hypothesis, not a general performance
claim. It must demonstrate state-of-the-art throughput together with compact
code/metadata and a dense resident payload working set.
