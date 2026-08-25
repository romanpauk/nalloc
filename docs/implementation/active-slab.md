# Compact active-slab policy

Date: 2026-08-25

Status: implemented selected-slab lookup, owner-local density hints, indexed
overflow repair, refill, empty retirement, small-runtime composition,
active-exhaustion remote drain, and bounded non-active polling

## Boundary and ownership

`nalloc_active_slab_table` is owner-thread state containing two compact ID
arrays and one packed policy word:

```text
active IDs          40 * 4 bytes = 160 bytes
partial hints       40 * 4 bytes = 160 bytes
repair mask + remote cursor         8 bytes
total                             328 bytes
```

It stores no metadata pointer, payload pointer, object cache, counter, lock, or
atomic object. The implemented small runtime places this table first in a
pointer-free 416-byte state beside the 80-byte owner domain and an eight-byte
bounded claim cursor/lifecycle tail. A later TLS wrapper can embed that exact
representation. Different threads' mutable states must not share a cache line.
The active array remains first, so its common indexed load is unchanged by the
cold hint/polling state. The upper 12 policy bits encode the bounded owner-only
remote cursor; see [remote-polling.md](remote-polling.md).

The registered owner thread exclusively writes the table, its page arena, and
the selected slab's local bitmap. Refill and retirement are cold policy calls.
The common allocation attempt reads one selected ID, then modifies only the
owner-local slab record. It performs no atomic operation, lock, global
mutation, OS call, tree/hash lookup, or payload access.

Each 64-byte external local bitmap record already reserved 28 tail bytes to
keep the bitmap on its own cache line. Indexed repair now gives the first eight
bytes a cold owner-only meaning:

```text
encoded next page ID       4 bytes
expected free-slot count   2 bytes
expected density category  1 byte
reserved                   1 byte
```

Zero remains the canonical unlinked representation. A next ID is encoded as
`page_id + 1`, so payload page zero remains usable and the all-ones page-ID
sentinel remains external to the representation. These are compact IDs, never
pointers. The link is outside payload, survives payload decommit, and is never
written by a remote thread. The local and remote planes remain 64 bytes each;
the index adds no mapped or committed metadata bytes.

## Selected-slab policy

Initialization fills every entry with the all-ones invalid page ID. Given a
validated runtime class, the inline allocation attempt is:

```text
anchor = active[class]
if anchor is invalid: slow
local = local_base + anchor * 64
slot = local bitmap allocate
if no slot: slow
return user_base + anchor * page_size + slot * class_size
```

The slow path first validates the selected descriptor, owner, shape, guarded
record readiness, and exact local bitmap. It derives availability with
`popcount`; no redundant occupancy counter is maintained. If capacity exists,
it allocates from the same slab. Otherwise it consults density hints/repair,
then creates a replacement through the existing transactional slab mechanism
only if policy finds no eligible old slab. Creation takes the first slot and
publishes the replacement ID last. A failed creation leaves the prior ID and
caller output unchanged.

The prior slab is necessarily full at replacement time. A same-owner free
observes the local bitmap summary before returning its bit. A full-to-partial
transition in a non-active slab writes its 32-bit anchor to that class's hint.
If a different unconsumed hint already exists, the owner also sets one ordinary
bit in the repair mask. Repeated frees to the now-partial slab do not rewrite
the hint. There is no atomic, payload access, or shared cache-line mutation.

Slow refill checks the one hint first. Dense partial slabs are preferred;
empty slabs are reused before new pages; sparse slabs remain allocation-idle so
they can drain. Sparse fallback is permitted only when the caller enables it
and slab creation reports logical arena exhaustion. The caller supplies
`dense_min_live`, so mechanism does not freeze a threshold.

Only competing hints invoke an exact descriptor/bitmap scan. The scan examines
at most the owner's eight chunks and reads only external metadata. During that
one repair, a 257-entry head/tail bucket table orders candidate compact IDs by:

```text
dense: increasing available slots (densest first)
empty
sparse: increasing available slots
```

The bounded bucket table occupies 2,056 bytes of cold stack. The owner writes a
link into each candidate record and publishes the existing per-class hint as
the head only after the full chain is constructed. Failure leaves the repair
bit set and publishes no partial head. The first eligible candidate is selected
and later exhausted slabs pop the next ID in O(1), rather than scanning all
descriptors again. The exact candidate scan remains available as a policy oracle
and benchmark mechanism.

Each indexed link records the availability and density category observed during
repair. A later free can change a linked slab without writing an additional
index cache line; selection detects the mismatch and rebuilds exact density
order. Full-to-partial transitions retain the existing one-hint behavior: a
competing transition sets the repair bit and invalidates the old chain by
replacing its head. Known-empty retirement discards the complete advisory chain
and sets repair before any remaining candidate can be selected. A selected link
is reset after its first allocation succeeds. Thus stale links may remain in
unreachable owner metadata, but no retired or stale entry remains selectable.

Known-empty retirement clears the descriptor span and releases logical pages
before invalidating a matching active ID or partial hint. Payload pages remain
committed under the current retention policy. A failed retirement preserves
all advisory references and cleanup ownership.

## Correctness and cost

Focused GoogleTests freeze the 160-byte active array and 328-byte owner table,
category boundaries, invalid initialization, selected-slab reuse, failed-refill
stability, replacement after exact exhaustion, dense hint selection, reusable
indexed repair, density reordering after indexed occupancy drift, interior-link
retirement, dense-over-empty ordering, sparse draining, empty reuse, explicit
no-capacity sparse fallback, known retirement, every C40 class, and 5,000
deterministic randomized allocations/frees against an independent live-address
set. A 32-slab randomized occupancy model independently predicts exact
candidates and counts. Corrupt next-ID rejection and a complete eight-chunk,
4,096-slab index build cover the production ceiling. An exhausted one-slot
active slab verifies remote drain and exact reuse without refill. Cursor
packing/bounds, prior-slab polling, and hard-capacity recovery are also covered.
The complete 433-test development suite and 432-test ASan+UBSan and TSan suites
pass. Dependency-aware clang-tidy, clang-format, the dependency-free Release
build, and MinGW Windows x64 cross-compilation also pass.

Cold structural validation scans exactly 80 IDs. Selected availability scans
at most four bitmap words, and creation searches at most the arena's eight
owned chunks before reporting no capacity. Repair is O(4,096 described pages +
256 availability buckets); indexed selection is O(1). Persistent owner state
remains 328 bytes per allocator thread. Eight bytes per existing local slab
record now carry link semantics, with zero plane-size growth.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Allocate + immediate return | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| active class 0 | 5.89 ns | 7.35 ns |
| active class 3 | 5.91 ns | 7.36 ns |
| active class 15 | 5.91 ns | 7.37 ns |
| active class 39 | 6.02 ns | 7.29 ns |
| hint selection + owner-only reset | 110 ns | 113 ns |
| exact repair scan, one chunk | 3.80 us | 3.96 us |
| exact repair scan, eight chunks | 31.4 us | 32.7 us |

The initial zero-additional-state design scanned on every exhausted active
slab. Its 3.6/29.0-us one/eight-chunk GCC result rejected that design: even a
256-slot slab would amortize roughly 14/113 ns per allocation, and one-slot
classes would pay the complete scan. The second 160-byte hint array is therefore
accepted by measured evidence. Hint selection is about 35 times cheaper than
the one-chunk exact scan. The active-only measurement used caller-owned fixture
state; the integrated engine remains explicit-context state, not an actual TLS
access or complete public `malloc` path.

The integrated index benchmark measures one exact one-chunk rebuild plus all
later O(1) selections. The final median GCC CPU time is 5.42 us for two
candidates, 7.40 us for eight, and 14.93 us for 32; an earlier unpinned run was
4.79/6.48/13.31 us. More importantly, the pinned warmed 64-byte
`LD_PRELOAD` workload with a 1,024-object live batch falls from 466.0 to 280.1
million cycles (-39.9%) while the batch-1 path is unchanged. Nalloc then uses
3.3% fewer cycles than jemalloc in this narrow batch workload. DSO `.text`
grows 1,088 bytes, from 86,268 to 87,356; TLS stays 416 bytes and process BSS
stays 1,224 bytes. Raw evidence and limitations are in
[`benchmark-results/2026-08-25-preload-partial-index-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-partial-index-wsl2-aarch64.txt).

A 1,028-byte heads-only rebuild table saved 96 DSO text bytes but required one
additional traversal of every candidate link and measured about 2% slower in
the batch-1,024 workload. It was rejected because the primary performance goal
outweighs 1,028 cold stack bytes and 96 text bytes here.

The density package grows the active-slab object from 1,248/1,188 to
3,044/3,160 text bytes with GCC/Clang, the slab object from 2,616/2,708 to
2,840/3,020 bytes, and adds a 232/288-byte classifier object. The complete core
archive grows from the prior active checkpoint's 59,936/66,533 bytes to
62,188/69,105 bytes: 2,252/2,572 bytes total.

GCC and Clang AArch64 assembly inline active allocation and known local return.
The loop contains one indexed 32-bit selected-ID load, ordinary local bitmap
loads/stores, bit scans, reciprocal multiply/shift, and the full-to-partial hint
branches. The usual active-slab return bypasses hint stores. It contains no
atomic instruction, lock, VM call, retry loop, or payload dereference.

The original 160-byte checkpoint remains in
[`benchmark-results/2026-08-25-active-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-active-slab-wsl2-aarch64.txt).
Current density results are in
[`benchmark-results/2026-08-25-slab-density-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-slab-density-wsl2-aarch64.txt).

## Next boundary

The active/density table is now joined with owner registration, node-pool
resolution, bounded arena refill, generic free routing, and complete close in
[small-runtime.md](small-runtime.md). The selected slab now acquire-drains its
isolated remote bitmap only after local exhaustion, as recorded in
[remote-active-slab.md](remote-active-slab.md).
[remote-polling.md](remote-polling.md) supplies bounded older-full-slab
discovery. Abandoned-owner reclamation is next. Threshold tables and hysteresis
remain tunable policy; normal-signature allocation and TLS bootstrap remain
Phase 7.
