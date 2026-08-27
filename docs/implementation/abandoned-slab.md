# Abandoned owner reclamation

Date: 2026-08-25

Status: slab and medium reconciliation implemented and cold-payload validated;
Phase 4 complete and Phase 5 ownership boundary complete

## Stable-domain decision

A thread that cannot close because objects remain live does not transfer those
slabs into another allocator thread's active set. It publishes its existing
owner arena through the immutable manifest, release-transitions the stable
registry token to `ABANDONED`, signals the node-local abandoned bitmap, and
discards only its private owner-state view (416 bytes at this checkpoint, 424
bytes in the current biased-reference layout).

One reaper wins the existing `ABANDONED -> ADOPTING` CAS and restores the arena
under the unchanged token. Registry `ACTIVE` during this transaction means the
reaper has exclusive maintenance permission; it does not make any recovered
slab available for allocation. Descriptors are not rewritten, so later frees
continue to route to the same permanent remote records.

The recovery API now has range-aware forms. Node metadata uses local array and
bitmap indices, while tokens and guarded manifests retain their global slot.
The integrated tests use a nonzero range beginning at slot 65.

## Reaper transaction

For every described slab anchor, the sole reaper:

1. acquire-drains all remote words into the ordinary local bitmap;
2. takes a fresh external snapshot;
3. leaves a slab live if any local slot remains allocated or a remote bit is
   pending;
4. retires descriptors and logical pages only for exact all-local-free and
   zero-remote state.

It then drains every isolated unit-slab remote bitmap and classifies remaining
prepared-run start descriptors against the isolated page bitmap. Live runs
remain reserved for the pass; a later adoption drains later completed returns.
If any live slab or medium run remains, the reaper republishes the
reduced arena manifest and returns the same domain to `ABANDONED`. No recovered
allocation enters an active allocation table. A later pass repeats this bounded
transaction after more remote returns.

If every slab is empty, the reaper retires the empty chunks and closes the
registry slot. Future registration activates a new nonwrapping token generation
and creates a new slab lifetime before allocation.

One caller-owned `nalloc_small_reaper` is 88 bytes: the existing 80-byte owner
domain, one state byte, and seven reserved bytes. It is cold progress state, not
per-thread allocator state. If final close observes a paused publisher, the
call returns `RETRYABLE` with the exact zero-chunk closing domain retained.
Another reaper can still process other abandoned domains; the same caller
resumes this one after the publisher releases. No hidden allocation, lock, or
global wait is introduced.

## Why empty retirement is race-safe

For each legal object, availability remains conserved across local and remote
metadata:

```text
live                  local 0, remote 0
remote free complete  local 0, remote 1
reaper drained        local 1, remote 0
```

A remote free paused before its release OR still has local bit zero, so the
reaper classifies the slab live and republishes it. An OR before the acquire
exchange is merged. An OR after the exchange remains pending and prevents the
zero-remote proof. Once all local bits are one and the remote words are zero,
every legal object has completed its unique return; a later OR for that slot
would be a caller double free, not an in-flight legal return.

The old owner's ordinary arena and bitmap writes are sequenced before its
release registry abandonment. The winning acquire-release adoption observes
the manifest and gives one reaper mutation permission. Live reabandonment again
release-publishes the updated manifest. No sequentially consistent operation is
required.

## Verification and cost

Focused GoogleTests cover empty slab/chunk/slot reuse with a new token
generation, live reabandonment followed by a final remote free, resumable close
around a paused publisher, and four concurrent remote producers racing the
reaper over all 256 slots. The complete 301-test development, ASan+UBSan, and
TSan suites pass. Clang-format, dependency-aware clang-tidy, dependency-free
Release, and MinGW Windows x64 cross-builds also pass.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Complete lifecycle | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| empty abandon/reclaim/reopen, class 0 | 7.13 us | 7.17 us |
| empty abandon/reclaim/reopen, class 39 | 7.08 us | 7.19 us |
| live reabandon/final remote return/reclaim/reopen, class 0 | 12.30 us | 12.42 us |
| live reabandon/final remote return/reclaim/reopen, class 39 | 12.28 us | 12.52 us |

These lifecycle benchmarks include guarded manifest publication/restoration,
the deliberate 512-descriptor validation scan, registry adoption and close,
chunk return and reacquisition, slot close and registration, and replacement
slab creation. They are not malloc/free latency measurements.

The core archive grows from 68,016/76,245 to 69,708/78,707 text bytes with
GCC/Clang, a 1,692/2,462-byte increase. `small_runtime.c` grows from
3,648/4,988 to 5,092/6,970 bytes. The range-aware recovery wrappers account for
the remainder. At this checkpoint owner allocation state remained 416 bytes;
prepared-medium state later reached 432 bytes and the current variable-large
composition is 456 bytes. Local and remote
slab records remain 64 bytes each, and the 88-byte reaper is caller-owned cold
state. Allocation, same-owner free, and remote free source paths are unchanged.

Raw commands and variability are in
[`benchmark-results/2026-08-25-abandoned-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-abandoned-slab-wsl2-aarch64.txt).

## Next boundary

Medium-aware reconciliation details and current measurements are in
[abandoned-medium.md](abandoned-medium.md). The current host exposes no suitable
cache-to-cache counter, which remains a portability rerun. Phase 5 next selects
measured regime and alignment thresholds.
