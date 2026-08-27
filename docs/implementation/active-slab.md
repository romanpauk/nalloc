# Compact active-slab policy

Date: 2026-08-25

Status: implemented selected-slab lookup, complete owner-local candidate
chains, density reorder, direct cold unlink, transactional refill,
active-exhaustion remote drain, and bounded non-active remote polling

## Boundary and ownership

`nalloc_active_slab_table` is owner-thread state containing one biased compact-
reference array, one compact-ID array, and one packed policy word:

```text
active references   41 * 4 bytes = 164 bytes
candidate heads     40 * 4 bytes = 160 bytes
reserved alignment word             4 bytes
reorder mask + remote cursor         8 bytes
total                               336 bytes
```

It stores no metadata pointer, payload pointer, object cache, counter, lock, or
atomic object. The small runtime places this table first in its pointer-free
456-byte `nalloc_thread` state beside one eight-byte prepared-medium record,
one 20-byte variable-large record, the 80-byte owner domain, and an eight-byte
bounded claim/lifecycle tail.
Different threads' states must not share a cache line.
The upper 12 policy bits encode the owner-only remote cursor; the low C40 bits
request density reorder for one complete class chain.

The registered owner exclusively writes the table, page arena, candidate
links, and selected slab's local bitmap. Remote writers modify only the
separate atomic return record. Local allocation and free use no atomic, lock,
global mutation, OS call, tree/hash lookup, or payload access.

Each 64-byte external local bitmap record contains a 23-byte prepared slot-ID
batch plus four policy bytes. Those final four bytes hold one owner-only encoded
next page ID:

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

The active-reference representation deliberately biases valid page IDs:

```text
zero              exhausted/unpublished
page_id + 1       valid active payload page
```

This preserves page ID zero and the complete valid 32-bit page-ID range. The
array has one extra permanently exhausted entry for the non-small size-class
sentinel. Consequently a zero-filled, unregistered TLS record can execute the
same attempt as a registered thread whose lane is exhausted, without consulting
lifecycle state or dereferencing geometry. Given a mapped class or sentinel,
the inline attempt is:

```text
active = active_reference[class]
if active is zero: transition
anchor = active - 1
local = local_base + anchor * 64
if local.prepared_count is zero: transition
slot = local.prepared_slots[--local.prepared_count]
return user_base + anchor * page_size + slot * class_size
```

Prepared-batch exhaustion first transitions out of line to extract up to 23
backing-bitmap slots. Total local exhaustion then invokes the existing class-
specific slab refill. Registration, regime selection, remote polling, VM
allocation, and slab creation stay out of line. A replacement reference is
published only after the new slab and first allocation succeed.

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

At the complete-chain checkpoint, the 435-test development suite, 434-test ASan+UBSan suite, and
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
persistent owner policy bytes     336
semantic prepared bytes/record     24
semantic policy bytes/record        4
additional mapped bytes             0
reorder stack bytes             2,056
```

Reorder is `O(candidates + 256)` and cold arbitrary unlink is
`O(candidates)`. Ordered selection is O(1). Active allocation is one biased
reference load, one prepared-count decrement, one byte slot load, and address
arithmetic. Same-owner free has no atomics;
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

At the complete-chain checkpoint, the Release DSO was 89,052 bytes of `.text`, 416 bytes of `.tbss` per thread,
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

The biased-reference/prepared-slot checkpoint had 336 policy bytes, 424
explicit thread bytes, and 448 preload TLS bytes. Its 440 development, 439
ASan+UBSan, and 439 TSan tests pass, as do formatting, dependency-aware tidy,
dependency-free Release, and MinGW cross-build gates. Its allocator comparison
and current footprint are recorded separately because they measure the public
`malloc`/`free` path rather than candidate-chain policy in isolation. The
The later prepared-medium record produced 432/456 bytes. The current
variable-large record makes the thread/preload values 456/480 bytes without
changing this table.

Pinned allocator comparisons at the complete-chain checkpoint still showed
important gaps: nalloc won the narrow 64-byte/batch-1,024 cycle measurement,
but jemalloc remained faster for the measured 4-KiB and one-slot 16/32-KiB
batches. The later prepared-slot epoch changes those narrow results without
establishing general allocator superiority.
Environment, commands, counters, and limitations are recorded in
[`benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt).
Current entry-path evidence is in
[`benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt).

## Next boundary

The next scaling checkpoint adds multithread local and producer/consumer
remote-free preload workloads. Batch-size and realistic-distribution evidence
must determine whether all classes keep the 23-slot representation or whether
some use a smaller prepared batch/direct bitmap consume path. Larger slab shapes
for one-/few-slot upper classes remain a separate RSS/fragmentation experiment.
