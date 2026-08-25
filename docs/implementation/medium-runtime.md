# Explicit-context medium runtime

Date: 2026-08-25

Status: first Phase 5 checkpoint implemented; not a public allocator API

## Boundary

`nalloc_medium_runtime` is an allocation-free composer over existing production
mechanisms. It accepts the stable `nalloc_owner_domain` already used by the
small engine, so slabs and page runs share one owner token, one eight-chunk
arena, and one remote-return registry. The runtime itself is read-only after
publication and is 32 bytes on a 64-bit target: three pointers, a bounded chunk
claim budget, and one reserved word. It adds no per-thread state.

This checkpoint accepts a nonzero size that rounds to 2 through 512 native
pages. Every run remains in one 512-page chunk and is aligned to the native
page size. Size-to-regime policy, larger alignment, multi-chunk extents, and
normal-signature C/C++ dispatch are outside this mechanism.

## Allocation transaction

The owner-only path performs these ordered steps:

1. Validate the runtime, registered owner, request shape, and caller-owned
   chunk-selection hints.
2. Reserve contiguous ordinary bits in the owner's current page arena.
3. If unavailable, drain the owner's current returned-run stack once and retry;
   then claim and initialize one chunk through the existing bounded node pool.
4. Prepare the arithmetic external run-head record through the guarded
   three-level run plane.
5. Commit the payload span through the injected VM backend.
6. Release-activate the run head with the stable owner token, exact page count,
   usable size, native alignment, and committed flag.
7. Prepare and publish the immutable external page-run descriptor span last.
8. Return the arithmetically reconstructed payload base.

The caller's output address is unchanged on every failure. A fallible step
before run-head activation returns only the resources acquired by this
transaction when their state is known. An uncertain run-plane unit retains its
exact reserved logical run rather than selecting that inaccessible head again.
Payload-commit failure returns the raw logical run. Descriptor preparation
failure retires or terminally quarantines the already-live external run head;
the descriptor is never partly published as a successful allocation.

Allocation currently invokes `commit` for every run lifetime, including reuse
of logically free pages retained by the process. Logical free does not
decommit. This keeps commitment and reclamation distinct but lacks external
committed/fresh-zero state, so the benchmark deliberately measures redundant
VM commit overhead. Adding compact external commitment state and batching VM
work is the next checkpoint, before thresholds are tuned.

## Local and remote return

Free derives the payload page ID and dense descriptor address arithmetically.
It accepts only an exact run base whose descriptor and accessible run-head
record agree on anchor, count, owner generation, native alignment, usable
size, committed flag, and `LIVE` state. Checked multiplication proves that the
recorded usable size fits the span. Interior and duplicate pointers reject.

A same-owner free performs `LIVE -> RETIRING`, clears the complete descriptor
span, restores ordinary owner-local page bits, and release-publishes
`AVAILABLE`. It uses no atomic on owner-local bitmap state, VM call, global
structure, or payload access. The run-head lifecycle CAS is cold medium
metadata, not shared owner-hot slab state.

A cross-owner free resolves the immutable target token's registry record,
acquires a publication lease, claims the external run, and release-publishes
its compact page ID to the versioned MPSC stack. It never touches the target's
owner-local arena or payload. Unlike one-bit small remote return, this medium
transaction uses the existing registry lease plus run/head atomics because one
bit cannot encode an arbitrarily sized page run.

The stable owner acquire-detaches and validates the complete bounded chain
before returning any page bits. Arena structure is validated before detach.
After detach, every reconciliation failure terminally changes the exact
registry record from `ACTIVE` to `QUARANTINED`. The lock-free transition
preserves outstanding publisher counts, rejects new leases, and retries only
publisher-count interference; it never waits for a lease to release. A lease
already acquired may finish external publication and release in the terminal
state. All state remains outside payload and retained for diagnosis.

## Ownership, progress, and cost model

Mutable state has three explicit owners:

- the current owner alone mutates the arena and ordinary chunk page bitmaps;
- each exact run lifetime is arbitrated by its external atomic run head;
- remote publishers and the owner drainer share only the target's isolated
  registry cache line and external returned run records.

No lock, spinlock, tree, hash, allocation, or payload bookkeeping exists in
the medium lifecycle. Arena search is bounded by eight chunks and one chunk's
eight bitmap words. Returned-run cleanup is bounded by 2,048 two-page records.
Registry and run-head CAS loops are lock-free: a failed CAS is shared progress,
and no transition waits for a state owned by a paused thread. VM commit may
block in the OS and is reported separately from that guarantee.

The 32-byte runtime is read-only. Run records, descriptors, arena bitmaps, and
registry records were existing external metadata, so this composition adds no
per-run or per-owner metadata. The new production object contributes 2,780
GCC / 3,344 Clang text bytes. Including the active-owner quarantine addition,
the complete archive grows by 3,032 / 3,676 bytes relative to the Phase 4
checkpoint.

## Verification and measured baseline

Focused GoogleTests cover compact layouts, size and output boundaries, local
and remote lifecycle with the complete payload protected, full-chunk automatic
drain/reuse, shared slab/run ownership, failure at run-plane/payload/descriptor
commit boundaries, interior and duplicate pointer rejection, corrupt detached
chain quarantine, quarantine with a paused publisher lease, and four-publisher
fan-in racing bounded owner drains. The complete 317-test development,
ASan+UBSan, and TSan suites pass. Clang-format, dependency-aware clang-tidy,
dependency-free Release, and MinGW Windows x64 cross-compilation also pass.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Complete measured lifecycle | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| allocate + local free, 9 pages | 283 ns | 289 ns |
| allocate + local free, 32 pages | 298 ns | 307 ns |
| allocate + local free, 512 pages | 769 ns | 779 ns |
| remote free + drain + reuse, 9 pages | 404 ns | 404 ns |
| remote free + drain + reuse, 32 pages | 419 ns | 420 ns |
| remote free + drain + reuse, 512 pages | 902 ns | 909 ns |

Every row includes payload `commit` on each allocation. These are integrated
mechanism/VM-policy baselines, not public `malloc` results and not a claim of
steady-state allocator performance. The 512-page case additionally pays full
descriptor-span publication/retirement and bitmap work. Assembly inspection
confirms VM calls occur on allocation, while local and remote bookkeeping free
paths contain no payload load or store.

Raw commands, variability, footprint, and assembly notes are in
[`benchmark-results/2026-08-25-medium-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-medium-runtime-wsl2-aarch64.txt).

## Next boundary

1. Add external committed/fresh-zero state and prove retained reuse skips
   unnecessary OS work without accessing payload.
2. Extend abandoned-domain reaping to classify and reconcile live medium run
   descriptors alongside slabs before a domain can close.
3. Generate and benchmark small/medium/large and alignment thresholds.
4. Add fixed-geometry large extent zones and only then compose public C
   allocation semantics, usable-size queries, `calloc`, and `realloc`.
