# Compact active-slab policy

Date: 2026-08-25

Status: implemented selected-slab lookup, owner-local density hints, exact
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
at most the owner's eight chunks and returns the densest dense and sparse
candidates plus the first empty slab. It reads only external metadata. Matching
corruption aborts without changing output; unrelated descriptors are skipped.
Candidate counts preserve the repair bit when more than one candidate remains.
No linked list or per-object cache is introduced.

Known-empty retirement clears the descriptor span and releases logical pages
before invalidating a matching active ID or partial hint. Payload pages remain
committed under the current retention policy. A failed retirement preserves
all advisory references and cleanup ownership.

## Correctness and cost

Focused GoogleTests freeze the 160-byte active array and 328-byte owner table,
category boundaries, invalid initialization, selected-slab reuse, failed-refill
stability, replacement after exact exhaustion, dense hint selection, competing
hint repair, dense-over-empty repair ordering, sparse draining, empty reuse,
explicit no-capacity sparse fallback, known retirement, every C40 class, and
5,000 deterministic randomized allocations/frees against an independent
live-address set. A 32-slab randomized occupancy model independently predicts
exact candidates and counts. An exhausted one-slot active slab verifies remote
drain and exact reuse without refill. Cursor packing/bounds, prior-slab polling,
and hard-capacity recovery are also covered. All 297 development, ASan+UBSan,
and TSan tests pass. Dependency-aware clang-tidy and clang-format, the
dependency-free Release build, and MinGW Windows x64 cross-compilation also
pass.

Cold structural validation scans exactly 80 IDs. Selected availability scans
at most four bitmap words, and creation searches at most the arena's eight
owned chunks before reporting no capacity. The table is the only new persistent
state: 328 bytes per allocator thread, independent of live object count.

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
