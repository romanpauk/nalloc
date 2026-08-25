# Production owner-domain registration

Date: 2026-08-25

Status: implemented registration and final close

## Decision and ownership

`nalloc_owner_domain` is the production owner-local lifetime handle that joins
the guarded node pool, registry-slot pool, global owner registry, and existing
page arena. It is exactly the unchanged 80-byte `nalloc_page_arena`: one compact
owner token, eight compact `(chunk_id, generation)` entries, and small ordinary
state. It adds no pointer, allocator allocation, atomic field, or universal
cache-line padding. The unique inactive representation is all zeroes.

The representation deliberately keeps ordinary alignment. One domain belongs
to one allocator thread, so its placement owner must prevent two threads'
mutable handles from sharing a hot cache line. Aligning every 80-byte handle to
64 bytes would instead round arrays/TLS instances to 128 bytes without fixing
placement policy. All shared mutations remain in the separately mapped and
cache-line-isolated registry record or the explicitly shared slot bitmap.

This is a mechanism boundary, not thread/NUMA policy. The caller chooses a
ready node and a local start hint. Future TLS registration can choose both from
topology and spread hints without changing this transaction.

## Registration transaction

Registration accepts only an inactive output and performs bounded cold work:

1. resolve and validate one `READY` node;
2. acquire one bit from its immutable global slot range;
3. arithmetically resolve the already-prepared guarded registry record;
4. activate that record with its next nonzero generation;
5. initialize a private page-arena candidate with the resulting 32-bit token;
6. publish the complete 80-byte candidate to the caller.

The output remains inactive unless every step succeeds. An empty or
transiently interfered slot scan reports `UNAVAILABLE`; policy can try another
hint or node later. Resolution failure after a bit is acquired, corrupt record
state, and generation exhaustion keep that bit claimed. This deliberately
quarantines only the inconsistent slot rather than making a broken lifetime
selectable again. The page-arena initialization cannot fail for an activated
token; its defensive failure path closes the record and releases the bit only
if every rollback step completes.

Node bootstrap already commits and initializes every registry page
intersecting its range. Registration therefore performs no VM operation and
never accesses an uncommitted record under the `READY` invariant.

## Final close

Final close is permitted only after the owner has retired all eight possible
chunks and reconciled its returned-run queue. The implementation validates the
compact token, node range, arena structure, and zero chunk count before shared
mutation. It then advances the exact record:

```text
ACTIVE -> CLOSING -> AVAILABLE -> slot bit available
```

`ACTIVE -> CLOSING` rejects new publisher leases. Existing leases may still
release in `CLOSING`. `finish_close` succeeds only when its acquire observations
prove both the publisher count and returned-run head empty. Until then close
returns `PENDING`, preserving the exact domain for a later caller-driven
attempt. A publisher-count race before the close CAS returns `RETRYABLE` after
one recheck. There is no loop, wait, helping obligation, or slot reuse while a
paused publisher retains a lease.

Only successful `CLOSING -> AVAILABLE` is followed by the slot-pool release
`fetch_or`. The registry release publication happens first; a later slot
acquire CAS observes the complete prior close. The ordinary owner-local handle
is zeroed after the slot return. If duplicate/corrupt slot state is detected
after the record became `AVAILABLE`, the stale handle is still cleared and the
result is `QUARANTINED`.

Abandonment is intentionally not folded into close. Thread-exit policy must
serialize the owned-chunk manifest, publish `ABANDONED`, and use the existing
recovery protocol. A recovered domain becomes `ACTIVE` under the same stable
token and can later use this final-close path once it is empty.

## Progress, memory order, and cost

Registration and close are cold, out-of-line operations. They contain no lock,
spin, OS call, public allocation, payload access, tree, or hash lookup.
Acquisition makes at most one acquire CAS per visited slot-pool word and skips
interference. Activation and close use the owner registry's exact bounded
state transitions. Final bit return is one release `fetch_or`. No sequentially
consistent operation is used.

The acquire slot CAS observes the prior slot release and complete registry
close. Registry activation release-publishes initialized queue and control
state before the token becomes usable. Close uses acquire observations for
publisher/queue quiescence, release-publishes `AVAILABLE`, and only then
release-publishes slot availability. The owner-local arena uses ordinary
loads/stores under single-writer ownership.

At the 4,095-slot node ceiling, a genuinely empty registration call scans 64
atomic leaves. Successful registration typically examines one leaf. Close has
constant work. The handle is 80 bytes per registered thread/domain; all other
bytes were already charged to the node pool, registry plane, and slot pool.

## Verification and measured cost

Six focused platform GoogleTests cover nonzero one-slot registration, close and
generation reuse; exhausted-output stability; a close with a paused publisher;
nonempty-chunk rejection and retirement; 64 concurrent exact-once slot claims;
and invalid/corrupt owner-local state. The concurrent test is part of the TSan
gate. No test or benchmark uses fixture registry records for this mechanism.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| register empty domain + final close | 78.3 ns | 77.3 ns |

The coefficient of variation was 0.31%/0.45%. Fixture setup reserves G1,
bootstraps a one-group production node, and prepares all 4,095 registry slots;
timing includes only registration and final close, with the start hint rotated
across slots.

The owner-domain object has 1,196/1,428 executable-section bytes and
1,436/1,820 bytes in the `size` text column for GCC/Clang. The complete archive
is 54,452/60,995 text bytes, exactly the object-size increase over the node-pool
checkpoint. AArch64 inspection keeps the entire transaction in cold sections;
it calls shared node, slot, registry, and arena mechanisms and contains no
payload dereference or VM call.

The complete 262-test development, ASan+UBSan, and TSan suites pass, along with
dependency-aware clang-tidy, clang-format, the dependency-free Release build,
and MinGW Windows x64 cross-compilation.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-owner-domain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-owner-domain-wsl2-aarch64.txt).

## Next boundary

Phase 2 has a complete production path from guarded node bootstrap through
owner registration, owned chunks/page runs, abandonment/recovery, and final
slot reuse. Phase 3 now consumes this mechanism in the
[explicit small-runtime engine](small-runtime.md). Phase 4 now connects its
remote-free and thread-abandonment lifecycle in
[abandoned-slab.md](abandoned-slab.md).
