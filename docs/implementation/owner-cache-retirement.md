# Owner cache retirement at maintenance safe points

Date: 2026-08-31

Status: Phase 6 logical cache retirement implemented for registered-owner
REPORT/RECLAIM safe points; automatic policy and pressure scheduling remain
open

## Boundary

A registered owner now reconciles logically free cached allocation state before
it reports or physically reclaims ordinary retained pages:

```text
read one generation-tagged request
  -> reconcile the owner's complete variable-container chain
  -> drain external remote slab bitmaps
  -> retire each consecutive empty current/queue-head slab
  -> if the current slab is live, retire at most one empty interior slab
  -> observe or reclaim ordinary RETAINED pages
  -> publish the owner report
```

This order matters. Variable-container retirement first returns empty extents to
the shared generated-zone pool. Small-slab retirement changes exact slab
descriptors to `RETAINED` and returns their ordinary page bits. A REPORT then
counts those pages; a RECLAIM can decommit them in the same safe point. No
payload page is needed for any bookkeeping step.

The composition is exposed internally as:

```c
nalloc_small_result nalloc_thread_retire_empty(
    const nalloc_small_runtime *runtime,
    nalloc_thread *thread);

bool nalloc_small_slabs_retire_empty_pass(
    nalloc_small_slabs *slabs,
    nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout);
```

These are owner-exclusive cold transitions. They are not called by repeated
prepared allocation, same-owner free, or remote free. The existing exhausted-
allocation request check and explicit/manual owner invocation are the only
callers.

## Ownership and representation

The owner already has complete state, so maintenance consumes it directly:

- the 24-byte variable state names the current container and the head and tail
  of the complete owner-local FIFO container queue;
- the 336-byte small-slab table names one current slab and one complete compact-
  ID circular queue per class;
- local bitmap and chain/queue links are owner-only external metadata;
- remote writers modify only isolated atomic return words;
- descriptors, heads, and page-arena bitmaps remain in their existing external
  metadata regions.

No pointer, link, bitmap, or scratch byte is placed in payload. No persistent
metadata, TLS field, counter, state enumeration, or cache line is added.

An initial implementation called the abandoned-owner resolver from each live
owner safe point. That resolver must scan the shared extent pool because an
abandoned owner has lost its local chain head. Reusing it for live owners would
make a node generation proportional to owners times extents and would discard
already-prepared complete state. The accepted split is deliberate:

```text
live owner       walk only its complete container chain
abandoned owner  resolve its immutable token across the shared pool once
```

Across all live owners, container work is therefore proportional to the sum of
owned containers, which cannot exceed shared pool capacity. Only abandoned
recovery pays the global G1/G4/G16 extent scan.

## Small-slab pass

For each of the 40 classes, the owner first drains and snapshots the current
slab. If it is empty, the existing exact retirement transaction removes it and
promotes the queue head. The pass repeats this O(1) head transition while the
promoted current slab is also empty. This makes the common all-free phase
linear in slabs and lets one safe point retire a complete empty class chain.
If it reaches a live current slab, it walks that class's circular queue once,
draining each inspected remote bitmap, and retires only the first empty
interior slab:

- the current and queue stay canonical after each exact unlink;
- a maintenance request remains bounded by the owner's 4,096 governed pages;
- head retirement never retraces a prefix, while arbitrary interior unlink
  remains at most one exact transaction;
- repeated REPORT generations make progress without adding policy counters;
- live slab order and stable ownership remain unchanged.

The queue traversal is bounded by the owner's eight chunks, or 4,096 pages.
Retiring an interior queue entry may retrace only the selected prefix in the
existing exact-unlink helper. Thus one class pass is at most two traversals of
the same collection, not nested scans over independent dimensions. The sum of
queue entries across all 40 classes is also at most 4,096 because every entry
occupies pages in that one owner arena.

The empty proof uses the existing two-plane rule. A release remote OR before an
owner exchange is acquired into the local bitmap. A racing OR after the
exchange remains in the remote word and prevents the final zero-remote proof.
Before the OR, its slot is still absent from the all-free local bitmap. A legal
return is therefore represented in at least one plane until drained, and cannot
be lost around retirement.

## Variable-container pass

The live owner first deactivates its current container, which prepends it to the
existing owner-local chain and preserves cleanup ownership even if later
validation fails. A structural preflight follows at most
`NALLOC_LARGE_CONTAINER_CHAIN_CAPACITY` links (386,560, the G16 pool ceiling),
checking exact owner/generation markers, link state, live-count bounds, and the
six-entry free-range cache.

The owner then walks that same chain once. Existing acquire drains merge local
and remote returned starts. A live container stays in place. An empty container
is retired by the existing exact head/descriptor/pool transaction and unlinked
only after that transaction succeeds. A failure leaves the remaining chain
reachable or preserves terminal quarantine ownership; it never exposes an
available partial lifetime.

The separate abandoned resolver retains the full shared-pool scan. It resets
stale owner-local links because no live thread can consume them, drains every
matching immutable owner token, retires empty containers, and reports whether
live ranges remain. This recovery dimension is not invoked by live owner
REPORT/RECLAIM.

## Progress and memory order

Repeated malloc and all free paths are unchanged. Requested maintenance uses:

- ordinary owner-only writes for local bitmaps, queues, chains, and arena bits;
- the existing acquire exchanges for slab and variable remote-return words;
- existing acquire/acquire-release/release exact lifecycle transitions;
- no mutex, spinlock, polling of another owner, or payload access;
- no OS call during logical retirement; only subsequent RECLAIM may decommit.

No new atomic operation or memory order was introduced. The remote-return race
argument is inherited rather than strengthened to sequential consistency.

## Bounds and footprint

```text
size classes                                  40
ordinary chunks per owner                      8
ordinary pages / queued one-page slabs      4,096
consecutive current/head retirements/pass    4,096 pages total
interior retirements after one live current       1 per class
variable free ranges per container              6
variable container chain, G16 ceiling      386,560
new persistent metadata                          0 bytes
new per-thread state                              0 bytes
```

The accepted Linux DSO text increase relative to the preceding manual-purge
checkpoint is 3,176 bytes with GCC and 3,704 bytes with Clang. The batched-head
follow-up adds 128/0 linked text bytes to the prior GCC/Clang checkpoint. Data,
BSS, TLS,
the 448-byte owner record, 960-byte process root, and all external metadata
records are unchanged. Public malloc/free and the allocation slow dispatcher
retain their preceding symbol sizes.

## Correctness and performance evidence

Focused tests cover:

- one live current slab plus multiple remote-empty queued slabs;
- one interior queued retirement after a live current and preserved topology;
- a live current followed by an empty queue, then a fully empty promoted chain;
- current-slab retirement followed by same-safe-point physical decommit;
- variable-container publication back to shared retention;
- inaccessible payload throughout local/remote bookkeeping;
- concurrent final remote returns racing owner drain/retirement;
- corrupt owner-chain rejection without a global fallback;
- abandoned reconciliation after the owner-local chain head is discarded.

Seven-repetition optimized medians on the WSL2 AArch64 host are:

| Boundary | GCC | Clang |
|---|---:|---:|
| Empty small pass | 46.1 ns | 45.7 ns |
| Retire one remote-empty C3 slab | 554 ns | 539 ns |
| Retire 128 empty C39 slabs / 4,096 pages | 38.8 us | 37.0 us |
| Scan 1,024 live C3 slabs | 141.4 us | 139.2 us |
| Scan 4,096 live C0 slabs | 563.3 us | 564.0 us |
| Live variable chain, one container | 65.2 ns | 71.4 ns |
| Live variable chain, 256 containers | 16.0 us | 18.5 us |
| Complete owner REPORT, no cached slab | 1.56 us | 1.76 us |
| Complete owner REPORT plus one retirement | 1.80 us | 1.98 us |

The 4,096-slab ceiling used five repetitions. The rejected global live-owner
resolver measured 18.6/10.2 microseconds even with no owned variable container;
the final empty live-owner chain costs about five nanoseconds. Full commands,
variability, rejected intermediate data, assembly, and section accounting are
in
[`2026-08-31-owner-cache-retirement-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-owner-cache-retirement-wsl2-aarch64.txt).

At this mechanism checkpoint, all 496 development tests and all 495
ASan+UBSan-enabled tests passed. Five directly shared tests passed under TSan:
the new final-remote-return retirement race, variable remote drain, abandoned
reaping, coordinator/owner progress, and concurrent manual purge. clang-format,
dependency-aware clang-tidy, dependency-free GCC, and MinGW Windows x64 builds
also passed. The later pressure-input experiment adds eight model tests and
leaves the complete development suite at 504 passing tests.

## Next boundary

Logical cache retirement is now ordered before owner retention reporting, and
the all-free phase no longer needs one generation per slab. Scoped cgroup
evidence now establishes that stale retained pages can push a later useful
phase over `memory.high`; see
[cgroup-pressure.md](../experiments/cgroup-pressure.md). The remaining Phase 6
policy work is to measure trigger/transition cost, choose hysteresis and
cadence, avoid discard/refault loops, and publish per-node policy/cursor state
when real NUMA node pools exist. A single manual call remains one bounded
coordinator transition; it is not a promise that every paused owner has already
answered.
