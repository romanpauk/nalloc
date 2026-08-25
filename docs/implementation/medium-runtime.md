# Explicit-context medium runtime

Date: 2026-08-25

Status: retained-payload and abandoned-owner Phase 5 checkpoints implemented;
not a public allocator API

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
5. Prepare the dense descriptor page and capture whether the reserved pages are
   all fresh, all retained, or mixed.
6. Skip the VM call for an all-retained span; otherwise commit the complete span
   through the injected backend.
7. Release-activate the run head with the stable owner token, exact page count,
   usable size, native alignment, and committed/whole-span-zero flags.
8. Publish the immutable external page-run descriptor span last.
9. Invoke the cold best-effort huge-page hook; its ordinary not-full check is
   O(1), and its result cannot change allocation success.
10. Return the arithmetically reconstructed payload base.

The caller's output address is unchanged on every failure. A fallible step
before run-head activation returns only the resources acquired by this
transaction when their state is known. An uncertain run-plane unit retains its
exact reserved logical run rather than selecting that inaccessible head again.
Descriptor preparation occurs before payload VM work, while ordinary page bits
give the owner exclusive access to the span. A skipped/retryable metadata
preparation can return known-safe logical pages. An uncertain metadata unit
retains them. Payload-commit failure writes `QUARANTINED` over the complete free
descriptor span and retains the logical bits; neither slab nor medium policy can
later mistake uncertain accessibility for retained storage. The descriptor is
never partly published as a successful allocation.

Logical free does not decommit. A successful live descriptor carries the
`COMMITTED` flag, so retirement replaces it with canonical `RETAINED` records.
An all-fresh successful run additionally carries `ZEROED`; mixed and retained
runs do not. The flags are duplicated in the run head only for exact lifetime
validation and future `calloc` routing, not as operation counters. See
[payload-state.md](payload-state.md) for the reusable transition.

## Local and remote return

Free derives the payload page ID and dense descriptor address arithmetically.
It accepts only an exact run base whose descriptor and accessible run-head
record agree on anchor, count, owner generation, native alignment, usable
size, committed flag, and `LIVE` state. Checked multiplication proves that the
recorded usable size fits the span. Interior and duplicate pointers reject.

A same-owner free performs `LIVE -> RETIRING`, replaces the complete descriptor
span with `RETAINED`, restores ordinary owner-local page bits, and
release-publishes `AVAILABLE`. It uses no atomic on owner-local bitmap state,
VM call, global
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
registry records were existing external metadata, so retained-state integration
adds no per-page, per-run, or per-owner metadata. Updated production `.text`
cost is recorded with the optimized benchmark below: the complete archive is
74,592/84,283 bytes with GCC/Clang, a 1,852/1,900-byte increase over this
document's first checkpoint.

## Verification and measured baseline

Focused GoogleTests cover compact layouts, size and output boundaries, local
and remote lifecycle with the complete payload protected, full-chunk automatic
drain/reuse, shared slab/run ownership, failure at run-plane/payload/descriptor
commit boundaries, interior and duplicate pointer rejection, corrupt detached
chain quarantine, quarantine with a paused publisher lease, and four-publisher
fan-in racing bounded owner drains. Medium-aware abandonment adds protected
payload, corrupt-head quarantine, and four-publisher reaper-race coverage. The
complete 326-test development, ASan+UBSan, and TSan suites pass. Clang-format,
dependency-aware clang-tidy, dependency-free Release, and MinGW Windows x64
cross-compilation also pass.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Complete measured lifecycle | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| allocate + local free, 9 pages | 283 ns | 289 ns |
| allocate + local free, 32 pages | 298 ns | 307 ns |
| allocate + local free, 512 pages | 769 ns | 779 ns |
| remote free + drain + reuse, 9 pages | 404 ns | 404 ns |
| remote free + drain + reuse, 32 pages | 419 ns | 420 ns |
| remote free + drain + reuse, 512 pages | 902 ns | 909 ns |

These historical rows include payload `commit` on every allocation. They are
the before-state baseline for the retained checkpoint, not public `malloc`
results. Current retained-reuse measurements and footprint deltas are recorded
in [payload-state.md](payload-state.md).

Raw commands, variability, footprint, and assembly notes are in
[`benchmark-results/2026-08-25-medium-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-medium-runtime-wsl2-aarch64.txt).

## Next boundary

Generated regime/alignment routing and the selected 32-KiB small boundary are
recorded in [allocation-policy.md](allocation-policy.md). Fixed-geometry large
zones and mixed-lifetime measurements now select the 1-MiB medium ceiling.
Next compose prefixed C allocation semantics and usable-size queries before
adding `calloc` and `realloc`.

Abandoned-owner composition is complete and recorded in
[abandoned-medium.md](abandoned-medium.md).
