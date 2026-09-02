# Compact small-slabs policy

Date: 2026-08-25

Status: implemented per-class slab lookup, complete owner-local circular reuse
queues, density reorder, direct cold unlink, transactional refill, exhaustion
remote drain, and exact queued-slab remote discovery

## Boundary and ownership

`nalloc_small_slabs` is owner-thread state containing one biased compact-
reference array, one compact-ID array, and one packed policy word:

```text
slab references     41 * 4 bytes = 164 bytes
reuse tails         40 * 4 bytes = 160 bytes
reserved alignment word             4 bytes
C40 reorder mask                    8 bytes
total                              336 bytes
```

It stores no metadata pointer, payload pointer, object cache, counter, lock, or
atomic object. The small runtime places it first in its pointer-free
448-byte `nalloc_thread` state beside one 24-byte variable-page slab record,
the 80-byte owner domain, and bounded claim/lifecycle state. Different threads'
states must not share a cache line. The low C40 policy bits request density
reorder for one class queue; all upper bits are zero.

The registered owner exclusively writes `nalloc_small_slabs`, the page arena,
reuse links, and `slab[class]` local bitmap. Remote writers modify only the
separate atomic return record. Local allocation and free use no atomic, lock,
global mutation, OS call, tree/hash lookup, or payload access.

Each 64-byte external local bitmap record contains a 21-byte cached slot-ID
batch, one two-byte contiguous slot sequence, and four policy bytes. Those final
four bytes have one owner-only meaning
according to whether the slab is in `slab[class]` or the reuse queue:

```text
slab[class]       encoded remote_poll_page
queued slab       encoded next reuse page ID
zero              empty remote_poll_page
```

`reuse_tail[class]` identifies a circular queue whose density head is
`reuse_tail.next`; a singleton points to itself. Every other owned slab is
linked, including full
slabs. The link is a compact ID, never a pointer. It survives payload decommit,
is never written remotely, and adds no mapping or commitment. The local and
remote planes remain 64 bytes each.

## Allocation and return policy

The slab-reference representation deliberately biases valid page IDs:

```text
zero              exhausted/unpublished
page_id + 1       valid slab payload page
```

This preserves page ID zero and the complete valid 32-bit page-ID range. The
array has one extra permanently exhausted entry for the non-small size-class
sentinel. Consequently a zero-filled, unregistered TLS record can execute the
same attempt as a registered thread whose lane is exhausted, without consulting
lifecycle state or dereferencing geometry. Given a mapped class or sentinel,
the inline attempt is:

```text
slab = slab[class]
if slab is zero: transition
anchor = slab - 1
local = local_base + anchor * 64
if local.cached_count is not zero:
    slot = local.cached_slots[--local.cached_count]
else if local.contiguous_slot_count is not zero:
    slot = local.first_contiguous_slot++
    --local.contiguous_slot_count
else:
    transition
return user_base + anchor * page_size + slot * class_size
```

Consumable-slot exhaustion first transitions out of line. It publishes a
contiguous backing-bitmap sequence of at least four slots, or extracts up to 21
IDs when the first sequence is shorter. Total local exhaustion then invokes the
existing class-specific slab refill. Registration, regime selection, remote
polling, VM allocation, and slab creation stay out of line. A replacement
reference is published only after the new slab and first allocation succeed.

When selection or creation changes `slab[class]`, the owner appends the
exhausted prior slab to the complete class reuse queue before publishing the
replacement. A later return to a queued slab sets that class's reorder bit.
Return to `slab[class]` changes the local bitmap only; no queue entry is
overwritten and no arena scan is needed to discover a
full slab after a remote return.

When reorder is requested, one bounded validation pass rejects an invalid ID,
cycle, local-record shape, or impossible occupancy before mutation. A second
infallible owner-only pass derives exact availability from each local bitmap
and places IDs into a 257-entry head/tail bucket table:

```text
dense: increasing available slots (densest first)
empty
sparse: increasing available slots
full
```

The bucket array uses 2,056 bytes of refill stack. Reorder inspects only the
complete reuse queue, never every descriptor in the owner's chunks. It
closes and publishes the new ring after all links are built. Later exhausted
slabs consume ordered heads in O(1), reset the selected link, and append the
prior slab in O(1).

Refill prefers an eligible local dense or empty slab before touching
shared remote-return state. If none exists, it drains the exhausted allocation
slab and inspects up to four exact queued slabs, or one complete shorter cycle.
`remote_poll_page` advances after every visit. Local
availability requests later density order but does not terminate discovery;
pending remote bits are independently acquire-drained in the same visit.
Density reorder preserves the poll ID, so a sparse prefix longer than one
polling window cannot restart or starve discovery. A new slab is created only
when `slab[class]` and the polled queue supply no eligible capacity. Sparse fallback
remains an explicit caller policy after logical arena exhaustion.

Known-empty retirement first finds the target and predecessor in the bounded
owner queue without mutation. It then runs the existing validating slab
retirement. Only after that succeeds does it splice the target from the queue.
Retiring `slab[class]` with a nonempty queue moves the density head into
`slab[class]` and preserves `remote_poll_page`. The post-retirement transition is infallible
owner-only metadata mutation; a failed slab retirement preserves every
reference and cleanup owner. There is no whole-arena queue reconstruction
or ordinary remote-discovery path. Corrupt topology quarantines
selection/retirement instead.

This follows the architecture rule that an exclusive owner maintains complete
state. Exact bounded scans remain appropriate for owner adoption, teardown,
statistics, and shared advisory-summary repair, but not as a fallback for live
owner allocation policy.

## Correctness and cost

Focused GoogleTests cover invalid initialization, selected reuse, transactional
creation failure, complete transition queues, density reorder after occupancy
changes, a sparse prefix longer than the four-slab poll window, poll-page
preservation, direct interior unlink, dense-before-empty ordering, sparse
draining, empty reuse, explicit sparse fallback, every C40 class, and deterministic
randomized live-set/occupancy models. Invalid next IDs, a premature cycle, and a
corrupt later queued-slab shape are rejected before selection or link mutation.
The production ceiling test builds and consumes 4,095 queued slabs across all
eight owner chunks.

At the complete-chain checkpoint, the 435-test development suite, 434-test ASan+UBSan suite, and
434-test TSan suite pass. Dependency-aware clang-tidy, clang-format, the
dependency-free Release build, MinGW Windows x64 cross-compilation, and
`git diff --check` also pass.

The growing dimensions and bounds are:

```text
classes/thread                    40
owned chunks/thread                8
pages/owned chunk                512
reuse-queue ceiling            4,096
availability buckets             257
persistent owner policy bytes     336
semantic allocation bytes/record 24
semantic policy bytes/record        4
additional mapped bytes             0
reorder stack bytes             2,056
```

Reorder is `O(queued_slabs + 256)` and cold arbitrary unlink is
`O(queued_slabs)`. Ordered selection is O(1). Allocation is one biased
reference load, one cached-count decrement, one byte slot load, and address
arithmetic. Same-owner free has no atomics;
cross-owner free remains one release bitmap RMW and does not touch this queue.

The predecessor implementation rebuilt the index by scanning 512--4,096 page
descriptors whenever multiple transition hints collided. A pinned release
profile attributed about 80% of a 4-KiB/batch-16 workload to those validating
mapping/descriptor probes. The complete-chain design removes that work:

| Preload workload | Predecessor wall time | Complete chain wall time |
|---|---:|---:|
| 4 KiB, batch 16 | 311 ns/pair | about 8--9 ns/pair |
| 16 KiB, batch 16 | 567 ns/pair | about 20 ns/pair |
| 32 KiB, batch 16 | 623 ns/pair | about 20 ns/pair |

The isolated optimized benchmark measures one reorder plus consumption of all
queued slabs. Median CPU time is 365/419/727 ns for 2/8/32 C3 slabs and
306/360/604 ns for 2/8/32 one-slot C39 slabs. These replace the old exact
one-chunk rebuild results of 5.42/7.40/14.93 microseconds.

At the complete-chain checkpoint, the Release DSO was 89,052 bytes of `.text`, 416 bytes of `.tbss` per thread,
and 1,224 bytes of `.bss`. Relative to the preceding partial-index checkpoint,
`.text` grows 1,696 bytes (+1.9%) while TLS, process BSS, and mapped metadata
are unchanged. This is a meaningful code-size cost; further optimization must
preserve the measured refill win and should first target the remaining
one-slot-class instruction count rather than add another recovery structure.

The obsolete exact arena scan remains available to tests and benchmarks as a
diagnostic oracle, but lives in a separate archive object. Validating allocation
adapters used only by tests/untrusted internal callers are separate as well.
Production slab policy references neither object, removing 1,024 aligned
`.text` bytes from `libnalloc.so`; the production validating-free boundary remains.

The biased-reference/cached-slot checkpoint had 336 policy bytes, 424
explicit thread bytes, and 448 allocator TLS bytes. Its 440 development, 439
ASan+UBSan, and 439 TSan tests pass, as do formatting, dependency-aware tidy,
dependency-free Release, and MinGW cross-build gates. Its allocator comparison
and current footprint are recorded separately because they measure the public
`malloc`/`free` path rather than reuse-queue policy in isolation. Later
consolidation into the variable-page slab record produces the 448-byte thread
and 472-byte allocator TLS layouts without changing `nalloc_small_slabs`.

Pinned allocator comparisons at the complete-chain checkpoint still showed
important gaps: nalloc won the narrow 64-byte/batch-1,024 cycle measurement,
but jemalloc remained faster for the measured 4-KiB and one-slot 16/32-KiB
batches. The later cached-slot epoch changes those narrow results without
establishing general allocator superiority.
Environment, commands, counters, and limitations are recorded in
[`benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt).
Current entry-path evidence is in
[`benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt).

## Next boundary

The exact-queue gate is recorded in
[`2026-08-30-small-remote-poll-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-remote-poll-wsl2-aarch64.txt).
The complete synthetic preload matrix now selects the 21-ID plus contiguous-
slot representation for all fixed-slot classes. Realistic application
distributions must still test whether a class-specific policy earns its code
and metadata cost. NUMA placement and retention remain separate policies.
