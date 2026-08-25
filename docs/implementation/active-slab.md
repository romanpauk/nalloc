# Compact active-slab policy

Date: 2026-08-25

Status: implemented selected-slab lookup, complete owner-local candidate
chains, density reorder, direct cold unlink, transactional refill,
active-exhaustion remote drain, and bounded non-active remote polling

## Boundary and ownership

`nalloc_active_slab_table` is owner-thread state containing two compact-ID
arrays and one packed policy word:

```text
active IDs          40 * 4 bytes = 160 bytes
candidate heads     40 * 4 bytes = 160 bytes
reorder mask + remote cursor       8 bytes
total                             328 bytes
```

It stores no metadata pointer, payload pointer, object cache, counter, lock, or
atomic object. The small runtime places this table first in its pointer-free
416-byte thread state beside the 80-byte owner domain and eight-byte bounded
claim/lifecycle tail. Different threads' states must not share a cache line.
The upper 12 policy bits encode the owner-only remote cursor; the low C40 bits
request density reorder for one complete class chain.

The registered owner exclusively writes the table, page arena, candidate
links, and selected slab's local bitmap. Remote writers modify only the
separate atomic return record. Local allocation and free use no atomic, lock,
global mutation, OS call, tree/hash lookup, or payload access.

Each 64-byte external local bitmap record already reserves 28 tail bytes. Four
bytes now hold one owner-only encoded next page ID:

```text
zero              chain end or unlinked record
page_id + 1       next candidate
```

The table head distinguishes a linked singleton from an unlinked zero record;
the complete chain topology distinguishes an interior tail. A linked partial
candidate cannot legally make another full-to-partial transition. The link is
a compact ID, never a pointer. It survives payload decommit, is never written
remotely, and adds no mapping or commitment. The local and remote planes remain
64 bytes each.

## Allocation and return policy

Given a validated class, the inline selected-slab attempt remains:

```text
anchor = active[class]
if anchor is invalid: refill
local = local_base + anchor * 64
slot = local bitmap allocate
if no slot: refill
return user_base + anchor * page_size + slot * class_size
```

The normal registered-thread refill uses an unchecked internal boundary after
the allocation dispatcher established the table, arena, class, and policy
contracts. The separately callable checked boundary retains complete cold
validation for tests and untrusted internal callers. Slow regime selection,
remote polling, VM allocation, and slab creation stay out of line.

When a non-active full slab first becomes partial, the owner prepends its
anchor to the complete class candidate chain. A later return to a non-active
candidate sets that class's reorder bit. The common active return changes the
local bitmap and owner table only; no candidate is overwritten and no arena
scan is needed to rediscover it.

When reorder is requested, one bounded validation pass rejects an invalid ID,
cycle, local-record shape, or impossible occupancy before mutation. A second
infallible owner-only pass derives exact availability from each local bitmap
and places IDs into a 257-entry head/tail bucket table:

```text
dense: increasing available slots (densest first)
empty
sparse: increasing available slots
```

The bucket table uses 2,056 bytes of refill stack. Reorder inspects only the
complete candidate chain, never every descriptor in the owner's chunks. It
publishes the new head after all links are built. Later exhausted slabs consume
ordered heads in O(1) and reset the selected link.

Refill prefers an eligible local dense or empty candidate before touching
shared remote-return state. If none exists, it drains the exhausted active
slab and performs bounded older-slab polling. A new slab is created only when
neither path supplies eligible capacity. Sparse fallback remains an explicit
caller policy after logical arena exhaustion.

Known-empty retirement first finds the target and predecessor in the bounded
owner chain without mutation. It then runs the existing checked slab
retirement. Only after that succeeds does it splice the target from the chain
and clear a matching active ID. The post-retirement splice is infallible
owner-only metadata mutation; a failed slab retirement preserves every
reference and cleanup owner. There is no whole-arena candidate reconstruction
path. Corrupt topology quarantines selection/retirement instead.

This follows the architecture rule that an exclusive owner maintains complete
state. Exact bounded scans remain appropriate for owner adoption, teardown,
statistics, and shared advisory-summary repair, but not as a fallback for live
owner allocation policy.

## Correctness and cost

Focused GoogleTests cover invalid initialization, selected reuse, transactional
creation failure, complete transition chains, density reorder after occupancy
changes, direct interior unlink, dense-before-empty ordering, sparse draining,
empty reuse, explicit sparse fallback, every C40 class, and deterministic
randomized live-set/occupancy models. Invalid next IDs, a cyclic chain, and a
corrupt later-candidate shape are rejected before selection or link mutation.
The production ceiling test builds and consumes 4,095 candidates across all
eight owner chunks.

The complete 435-test development suite, 434-test ASan+UBSan suite, and
434-test TSan suite pass. Dependency-aware clang-tidy, clang-format, the
dependency-free Release build, MinGW Windows x64 cross-compilation, and
`git diff --check` also pass.

The growing dimensions and bounds are:

```text
classes/thread                    40
owned chunks/thread                8
pages/owned chunk                512
candidate-chain ceiling        4,096
availability buckets             257
persistent owner policy bytes     328
semantic bytes/local slab record    4
additional mapped bytes             0
reorder stack bytes             2,056
```

Reorder is `O(candidates + 256)` and cold arbitrary unlink is
`O(candidates)`. Ordered selection is O(1). Active allocation remains one ID
load plus local bitmap and address arithmetic. Same-owner free has no atomics;
cross-owner free remains one release bitmap RMW and does not touch this chain.

The predecessor implementation rebuilt the index by scanning 512--4,096 page
descriptors whenever multiple transition hints collided. A pinned release
profile attributed about 80% of a 4-KiB/batch-16 workload to those checked
mapping/descriptor probes. The complete-chain design removes that work:

| Preload workload | Predecessor wall time | Complete chain wall time |
|---|---:|---:|
| 4 KiB, batch 16 | 311 ns/pair | about 8--9 ns/pair |
| 16 KiB, batch 16 | 567 ns/pair | about 20 ns/pair |
| 32 KiB, batch 16 | 623 ns/pair | about 20 ns/pair |

The isolated optimized benchmark measures one reorder plus consumption of all
candidates. Median CPU time is 365/419/727 ns for 2/8/32 C3 candidates and
306/360/604 ns for 2/8/32 one-slot C39 candidates. These replace the old exact
one-chunk rebuild results of 5.42/7.40/14.93 microseconds.

The Release DSO is 89,052 bytes of `.text`, 416 bytes of `.tbss` per thread,
and 1,224 bytes of `.bss`. Relative to the preceding partial-index checkpoint,
`.text` grows 1,696 bytes (+1.9%) while TLS, process BSS, and mapped metadata
are unchanged. This is a meaningful code-size cost; further optimization must
preserve the measured refill win and should first target the remaining
one-slot-class instruction count rather than add another recovery structure.

The obsolete exact arena scan remains available to tests and benchmarks as a
diagnostic oracle, but lives in a separate archive object. Checked allocation
adapters used only by tests/untrusted internal callers are separate as well.
Production active policy references neither object, removing 1,024 aligned
`.text` bytes from `libnalloc.so`; the production checked-free boundary remains.

Pinned allocator comparisons still show important gaps: nalloc wins the narrow
64-byte/batch-1,024 cycle measurement, but jemalloc remains faster for the
measured 4-KiB and one-slot 16/32-KiB batches. This checkpoint removes a severe
algorithmic cliff; it does not establish general allocator superiority.
Environment, commands, counters, and limitations are recorded in
[`benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt).

## Next boundary

The next local-policy experiment should evaluate larger slab shapes for the
one-/few-slot upper classes against cycles, retained/committed/RSS bytes, page
faults, and `.text`. The next scaling checkpoint adds multithread local and
producer/consumer remote-free preload workloads. The simplification audit in
the architecture classifies the remaining repair paths as either quiescent
ownership reconciliation or a justified shared lock-free advisory summary.
