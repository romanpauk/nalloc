# Compact active-slab policy

Date: 2026-08-25

Status: implemented selected-slab lookup, reuse, refill, and empty retirement;
partial-slab density selection remains

## Boundary and ownership

`nalloc_active_slab_table` is caller-owned thread state containing exactly one
32-bit payload page ID for each generated size class:

```text
40 classes * 4 bytes = 160 bytes
```

It stores no metadata pointer, payload pointer, object cache, counter, lock, or
atomic object. The future runtime may place this table in TLS beside the
80-byte owner domain and a compact node identifier. This mechanism leaves
placement to that runtime: different threads' mutable tables must not share a
cache line, but universal 64-byte alignment would expand ordinary arrays of
160-byte tables to 192 bytes without proving better placement.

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
it allocates from the same slab. Otherwise it creates a replacement through
the existing transactional slab mechanism, takes its first slot, and publishes
the replacement ID last. A failed creation leaves the prior ID and caller
output unchanged.

The prior slab is necessarily full at replacement time. It remains externally
described and owner-routed; it is not leaked, migrated, linked through payload,
or incorrectly retired while objects remain live. Same-owner frees continue to
reach it arithmetically. Selecting such a slab again after it becomes partial
belongs to the next density/category package. Until that package exists, this
is a bounded selected-slab policy rather than the public small allocator.

Active-empty retirement clears the descriptor span and releases logical pages
before invalidating the selected ID. Payload pages remain committed under the
current retention policy. A failed retirement preserves the ID and cleanup
ownership.

## Correctness and cost

Five focused GoogleTests freeze the 160-byte layout, invalid initialization,
selected-slab reuse, output/ID stability after failed refill, replacement only
after exact exhaustion, one active slab for every C40 class, and 5,000
deterministic randomized allocations/frees against an independent live-address
set. The complete 272-test development, ASan+UBSan, and TSan suites pass, along
with dependency-aware clang-tidy, clang-format, the dependency-free Release
build, and MinGW Windows x64 cross-compilation.

Cold structural validation scans exactly 40 IDs. Selected availability scans
at most four bitmap words, and creation searches at most the arena's eight
owned chunks before reporting no capacity. The table is the only new persistent
state: 160 bytes per allocator thread, independent of live object count.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Allocate + immediate return | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| active class 0 | 5.89 ns | 7.32 ns |
| active class 3 | 5.86 ns | 7.33 ns |
| active class 15 | 5.89 ns | 7.35 ns |
| active class 39 | 5.87 ns | 7.25 ns |
| cold selected-slab reuse, class 3 | 65.0 ns | 60.3 ns |

Contemporaneous direct-slab medians were 5.86--5.89 ns with GCC and
7.27--7.30 ns with Clang. The active-ID lookup therefore has no resolved cost
above run variability in this fixture. This is still runtime fixture state,
not an actual TLS access or complete `malloc` path.

The active-slab object contributes 1,248/1,188 text bytes with GCC/Clang. The
new checked slab-availability query grows the slab object by 324/312 bytes. The
complete core archive grows from the guarded-slab checkpoint's
58,364/65,033 bytes to 59,936/66,533 bytes: 1,572/1,500 bytes total.

GCC and Clang AArch64 assembly inline the active lookup and slab allocation.
The loop contains one indexed 32-bit selected-ID load, ordinary local bitmap
loads/stores, bit scans, reciprocal multiply/shift for return, and unsigned
address arithmetic. It contains no atomic instruction, lock, VM call, retry
loop, or payload dereference.

Raw environment, commands, variability, footprint, and assembly notes are in
[`benchmark-results/2026-08-25-active-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-active-slab-wsl2-aarch64.txt).

## Next boundary

Add owner-local full/dense/sparse/empty categories and a bounded partial-slab
selector without growing the common active lookup. The selector must recover
capacity returned to older full slabs, prefer dense partial slabs, and expose
mechanism rather than freeze thresholds. Only then should the prefixed
small-only API join runtime size mapping, owner state, and arena refill.
