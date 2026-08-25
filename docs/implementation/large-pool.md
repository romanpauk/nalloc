# Guarded large-zone metadata pool

Date: 2026-08-25

Status: separately mapped immutable directory and all generated atomic extent
groups plus the external large-head lifecycle implemented; lazy head-plane,
descriptor, and payload VM composition remain

## Contract

The large pool materializes the fixed partition without placing any state in
payload pages. Bootstrap exclusively reserves one guarded metadata region,
commits and initializes every generated extent group, and publishes a complete
`READY` handle only after initialization succeeds. A failed reserve or commit
publishes nothing. If reservation release fails during rollback, the caller
receives the exact cleanup-only handle and may retry release.

The reservation contains three categories:

```text
inaccessible leading guard (allocation granularity)
4-KiB immutable/read-mostly zone directory page
64-byte explicitly shared atomic group lines
native-page alignment tail
inaccessible trailing native-page guard
```

The 128-byte directory uses only compact 16-bit first-group/count records for
25 zones. It occupies a whole 4-KiB page so a future optional protection policy
can make it read-only without also protecting mutable atomics. Normal
allocation/free never toggles protection. Groups start on the next native page;
each group is exactly one independently contended cache line. The pool handle
is one caller-owned 64-byte line. No group or directory byte is stored in,
derived from the contents of, or lost when decommitting payload.

The baseline currently accepts only the generated 4-KiB geometry. Other native
page sizes retain the ordinary geometry until they have page-size-specific
large-zone records. Fixed profile totals are checked in O(1) during claims;
bootstrap and canonical inspection additionally validate all generated
partition spans.

## Claim and release

The caller supplies zone, group, and extent hints. Hints are policy; the pool
is mechanism. Claim resolves the immutable zone slice, scans circularly through
at most that zone's generated group count, and delegates to the one-word
atomic-slot claim. A successful acquire CAS owns one complete extent. Failed
CAS attempts imply another claimant made progress, and the scan never waits for
another thread. It performs no lock, OS call, allocation, stored-pointer chase,
or payload access.

Release resolves the exact zone-local group and anchor, then performs the
existing release OR. The future runtime must retire the large head and every
published page descriptor before this operation. That release/acquire pair
publishes the external retirement to the next claimant. The advisory per-group
summary remains relaxed because authoritative leaf fallback cannot hide a free
extent. No stronger ordering is introduced by the pool.

The group line is deliberately shared. Policy should distribute cursors among
independent groups, but an exhausted claim may inspect every group in its zone.
The worst current case is 164 cache lines in G16. This is bounded cold
large-allocation work, not a small-allocation fast path.

## Metadata budget

At 4-KiB pages the fixed committed/reserved costs are:

| Profile | Groups | Largest zone | Group bytes | Usable committed | Guarded reservation |
|---|---:|---:|---:|---:|---:|
| G16 | 1,510 | 164 | 96,640 | 102,400 | 110,592 |
| G4 | 386 | 41 | 24,704 | 32,768 | 40,960 |
| G1 | 112 | 11 | 7,168 | 12,288 | 20,480 |

`usable committed` includes the 4-KiB directory page and final page-rounding
padding. This metadata is a fixed geometry cost rather than a per-live-byte
cost. G16's 100 KiB commitment governs a 2-TiB virtual large tail. Eagerly
committing it avoids metadata faults during later large claims; a lazy variant
is policy work only if measurements show this small fixed working set matters.

## Verification and measured mechanism cost

Focused GoogleTests freeze all three profile sizes, every directory/group
mapping, guards and alignment, exact cross-group claims, full-zone exhaustion,
duplicate release, unchanged failed outputs, eight-thread uniqueness, atomic
lock freedom, corruption rejection, reserve/commit failure, failed cleanup,
and cleanup retry. The fake VM verifies initialization occurs inside the
separate committed metadata reservation.

On WSL2 AArch64, seven-repetition Release medians are:

| Operation, G1 zone 0 | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| claim + exact release | 18.9 ns | 24.7 ns |
| failed scan of 11 exhausted groups | 167 ns | 179 ns |

These exclude size-to-zone mapping, external heads/descriptors, payload
commit, page faults, public dispatch, and application payload access. They are
mechanism baselines, not allocator throughput. The production object occupies
3,488/4,064 bytes in the GCC/Clang `size` text column. The complete core archive
is 86,208/97,459 text bytes at this checkpoint. Raw scope, commands, and
results are in
[`benchmark-results/2026-08-25-large-pool-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-large-pool-wsl2-aarch64.txt).

## Next transaction

The external [large-head mechanism](large-head.md),
[lazy plane, and cross-chunk descriptors](large-metadata.md) are now
implemented. The next checkpoint composes them with payload VM work. Allocation
must claim the extent, prepare all external metadata, commit only requested
payload pages, publish descriptors/head last, and roll back or quarantine every
failed VM step. Free must arithmetically
validate the exact base, retire descriptors/head, decide retention separately
from logical free, and only then release-publish the extent bit. Protected cold
payload tests must prove both local and cross-thread free remain metadata-only.
Once the requested range is completely committed, policy may apply the existing
complete-subrange huge-page preference helper; advice failure cannot change
allocation correctness, and sparse tails remain uncommitted/unadvised.
