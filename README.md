# nalloc

Nano Allocator is a planned high-performance C/C++ allocator built around
fixed virtual-address geometry, out-of-band metadata, thread-owned slabs, and
metadata-only remote frees.

Implementation has started with the Phase 0 foundation, isolated Phase 0A
architecture experiments, and the complete Phase 1 production mechanisms:
checked arithmetic, compact IDs, fixed geometry, and an allocator-agnostic
shadow mapper, the generated eight-byte page descriptor, and owner-local/remote
bitmap primitives, plus the generated C40 size-class/slab-shape mapper. Phase 2
now includes the injected VM interface, Linux/Windows reserve/commit lifecycle
backends, transactional guarded G16/G4/G1 geometry bootstrap, the independently
modeled 512-page chunk bitmap/run-search mechanism, and its
pointer-free hierarchical chunk directory. A caller-selected transactional
page-pool shard now integrates those mechanisms with lazy external-metadata
commit and rollback, but its lock makes it a reference/rollback oracle rather
than the production synchronization design. Its replacement now has a
one-cache-line lock-free claim primitive for each 256-chunk group and a dense
eight-byte lock-free lifecycle/owner-generation word for each chunk. A compact
skip-don't-wait metadata commit-unit lifecycle now supplies explicit rollback
and quarantine states. A guarded lifecycle plane, two-level lazy commit-state
hierarchy, and failure-atomic VM transaction now connect that protocol to the VM
backend. Bounded global chunk selection, owner-local page arenas, external
descriptor publication, run-head state, the owner registry/returned-run queue,
and node-local abandoned-domain discovery are also implemented. A cold
stable-domain recovery transaction now joins the one-cache-line owned-chunk
manifest to guarded external-state validation, rollback signaling, and registry
reactivation without rewriting live ownership. Acquire-detached medium-run
chains are now validated, retired, and returned to the owner-local page bitmap;
corruption quarantines only that stable domain. The production run-record plane
now uses three-level lazy commitment and arithmetic readiness resolution with no
additional eagerly committed root page. The owned-chunk manifests now also use
lazy guarded arithmetic placement, and production recovery no longer accepts
fixture manifest storage. The explicitly shared owner registry now has a
separate lazily committed guarded plane with arithmetic slot and token routing.
A compact lock-free bitmap now allocates contiguous global registry-slot ranges,
and abandoned discovery maps node-local bits over nonzero ranges. A guarded
production node pool now owns the claim directory, contiguous claim groups,
abandoned set, and slot pool, and prepares every assigned registry page before
publishing direct scans. Compact production owner-domain registration now
acquires and activates those node slots, exposes the existing 80-byte page
arena as owner-local state, and returns a slot only after nonblocking final
close proves publishers and returned runs quiescent. Phase 3 now composes these
pieces with every generated C40 slab class in an explicit-context small-runtime
engine: an exact 424-byte pointer-free owner state, bounded automatic chunk
refill, arithmetic same-owner free routing, density policy, and complete close.
Normal-signature allocation/TLS bootstrap was deferred to Phase 7. Phase 4
routes cross-owner frees to one release RMW in the isolated remote slab shadow,
acquire-drains the active slab on exhaustion, and drains every slab during final
close without adding metadata. Bounded owner-side metadata polling discovers
non-active remote returns without adding a second remote-free atomic or growing
the then-416-byte thread state. Quiescent threads now publish their stable domain to an
88-byte caller-owned reaper, which drains but never allocates from live slabs,
reabandons them, and retires only proved-empty slabs/chunks after the final
remote return. Protected-page tests and an optimized discard/residency probe
now show that remote free, owner drain, and abandoned-slab reaping do not touch
or re-resident cold payload pages. Phase 4 is complete; cache-to-cache counters
remain a portability measurement for hardware that exposes them. Phase 5's
first explicit-context medium path now handles native-page-aligned runs of 2
through 512 pages. It composes the owner arena, guarded run shadow, descriptor
span, owner registry, and returned-run reclaimer without adding thread state or
payload metadata. Local and remote free remain metadata-only, including with
protected payload pages. Retained commitment/fresh-zero state and abandoned-
owner medium reconciliation are now integrated. Generated large zones reserve
the final geometry eighth, exclude it from ordinary node pools, and materialize
all atomic extent groups in a guarded external metadata pool with a page-
separated immutable directory. A 32-byte external large head now provides
lock-free shared lifetime and retained committed-prefix state without thread
ownership. Its shared-shadow lazy plane and bounded cross-chunk descriptor
publication now compose with suffix-only payload commitment, exact retained
reuse, metadata-only cross-thread free, and complete-subrange huge-page
preference through the 1-GiB ceiling. Mixed-phase retained-residency and contention
measurements now select a 1-MiB medium/large cutover for the 4-KiB profile while
retaining both generated candidates for experiments. Prefixed C dispatch and
checked/trusted explicit-context `calloc` and `realloc` now compose all three
regimes with overflow checks, external fresh-zero proofs, capacity reuse, and
failure-preserving moves. Same-owner medium realloc can now exact-claim or
return an adjacent page suffix through a versioned external shape transaction;
busy adjacency falls back to moving without changing ordinary malloc/free.
Cold owner and global-large statistics now derive live, remote-pending,
retained, committed, quarantined, and unresolved state from existing external
metadata without hot-path counters. Distinct explicit-context `aligned_alloc`
and POSIX rules route exact alignments through the same mechanisms without
headers. Phase 6 now begins with an owner-exclusive eager-reclamation
transaction: it removes an exact retained ordinary-page run from selection,
decommits it in one batch, publishes fresh external descriptors, and restores
logical availability; uncertain VM failure quarantines the exact claim. It also
invalidates the old huge-page advice hint so a later dense refill can request
huge backing again. An eight-byte caller-owned retention policy now drives a
bounded quiescent owner scan over at most eight chunks, prefers complete
retained chunks, and delegates each selected span to that exact transaction.
It adds no persistent metadata, hot-path operation, or automatic discard
threshold. The explicit allocation runtime now exposes this as an opt-in
checked owner-maintenance call without draining remote returns or touching
shared large extents. Real-runtime workloads now show the central tradeoff on
the measured host: whole-chunk reclaim removes 2 MiB and refills with one
huge-page fault, while reclaiming 448 pages around a 256-KiB survivor removes
1.75 MiB but splits huge backing and incurs 448 faults on immediate refill.
This supports whole-chunk-first selection but does not yet choose automatic
thresholds or scheduling. Bounded delay and eight-cycle phase profiles further
show that time alone does not release retained RSS, every sparse reclamation
repeats 448 faults under churn, and a refilled sparse chunk may take tens of
seconds to regain huge backing asynchronously. A full eight-chunk owner
workload now shows exact retained ceilings: each retained chunk preserves 2 MiB
of RSS/huge backing and saves one immediate huge-page refill fault. Targeted
`MADV_PAGEOUT` measurements now bound the other side: reclaimed lazy pages
become fresh-zero/refault state, while reclaimed retained-dirty pages preserve
content but still fault and may lose huge backing.
Phase 7 now has its first constrained public C checkpoint. Linux builds produce
exactly `libnalloc.so`; a startup-preloaded dedicated child can use the prefixed
or normal malloc-family symbols through allocation-free lazy process bootstrap
and initial-exec owner TLS. A real CTest child covers the C operations and
cross-thread remote free. This is a measurement preview rather than arbitrary
application compatibility: automatic TLS teardown, bootstrap contention
fallback, foreign-allocator handoff, `fork()`, and loader/unload ordering remain
open. See [the preload contract](docs/implementation/preload.md).
The first performance pass gives the child workload a configurable live batch,
inlines the one public malloc dispatch, and reuses the public free boundary's
page ID and descriptor routing. A follow-up owner-local candidate chain now
records every non-active full-to-partial transition, density-reorders only that
complete structure, and unlinks cold retirement directly. Allocation policy no
longer reconstructs candidates by scanning the owner arena. That checkpoint
changed neither TLS nor mapped metadata and removed a severe repeated-refill
cliff. The current pass composes one 24-byte recent-return lane with biased
zero-is-exhausted active references and a 23-slot prepared allocation batch in
each existing owner-local slab record. Fresh unregistered TLS therefore fails
the ordinary attempted consume and enters registration out of line; a prepared
hit has no lifecycle branch or bitmap RMW. The resulting 424-byte
`nalloc_thread` and 448-byte preload TLS add no mapped metadata or payload
metadata. In the narrow 64-byte immediate-pair Release workload nalloc now uses
fewer cycles than the measured system allocator, mimalloc, and jemalloc. These
are narrow checkpoints, not a general performance claim. Measuring every C40
class boundary confirms that nalloc wins the immediate-pair cycle comparison
at all 40 sizes, but jemalloc wins almost the entire live-batch-16 comparison.
The split identifies repeated upper-class slab transitions as the next problem
without weakening the minimal prepared hit.

Start with:

- [Architecture](docs/architecture.md)
- [Implementation roadmap](docs/roadmap.md)

Configure, build, and test the development preset with:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

Additional presets cover `sanitize`, `tsan`, `benchmark`, `experiment-sanitize`,
and `tidy`. GoogleTest and Google Benchmark are pinned and fetched only when
their targets are enabled. The `format`, `check`, `environment-report`,
`size-report`, and `assembly-report` targets provide the initial quality and
measurement tooling.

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
batch size (1..1,024). Warmup is normalized to at least 1,048,576 pairs for
every batch size.

Architecture probes use the `experiment` preset. For example:

```sh
cmake --preset experiment
cmake --build --preset experiment
build/experiment/experiments/nalloc_geometry_probe --profile=g16
build/experiment/experiments/nalloc_size_class_probe
build/experiment/experiments/nalloc_bitmap_probe
build/experiment/experiments/nalloc_reciprocal_probe
build/experiment/experiments/nalloc_discard_probe --bytes-mib=32 --iterations=3
build/experiment/experiments/nalloc_cold_payload_probe
build/experiment/experiments/nalloc_retention_workload_probe --cycles=8
build/experiment/experiments/nalloc_retention_workload_probe \
  --reuse-delay-ms=1000 --scenario=all
build/experiment/experiments/nalloc_retention_workload_probe \
  --collapse-delay-ms=30000 --scenario=sparse
build/experiment/experiments/nalloc_retention_workload_probe \
  --scenario=ceiling --retained-chunks=4
build/experiment/experiments/nalloc_discard_probe \
  --bytes-mib=32 --iterations=7 --thp=all --reclaim=pageout
```

Recorded experiment reports live under [docs/experiments](docs/experiments/).
The current packages cover geometry, size classes/slab shapes, bitmap remote
returns, reciprocal slot indexing, OS page discard/refault behavior, and real
allocator retention/reclamation workloads.
Production mechanism notes live under
[docs/implementation](docs/implementation/).

The design is a benchmarkable hypothesis, not a performance claim. In
particular, it must demonstrate that its deliberately constrained geometry and
ownership model can approach state-of-the-art small-allocation throughput while
using less resident metadata and maintaining denser payload pages.
