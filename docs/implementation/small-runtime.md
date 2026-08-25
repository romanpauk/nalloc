# Explicit small-runtime engine

Date: 2026-08-25

Status: implemented Phase 3 integration for every generated C40 class; the
first Phase 4 remote-return extension is integrated separately and normal-
signature allocation/TLS bootstrap is Phase 7

## Boundary and state

The small runtime is the first production composition of the previously
independent geometry, node pool, owner domain, page arena, slab, active-slab,
and density packages. It remains an explicit-context internal engine. It does
not introduce a process singleton, a TLS model, or symbols that can interpose
GoogleTest, Google Benchmark, or sanitizer allocation.

The read-only `nalloc_small_runtime` contains four pointers and two 32-bit
words: geometry layout, node pool, VM backend, 40 canonical density policies,
bounded chunk-claim attempt budget, and reserved zero. It is immutable after
publication and must outlive every registered thread using it.

Each allocator thread exclusively owns this exact pointer-free state:

```text
active slab IDs                 160 bytes  offset   0
candidate-chain heads           160 bytes  offset 160
density reorder + remote cursor   8 bytes  offset 320
owner domain                     80 bytes  offset 328
claim group/local cursor          6 bytes  offset 408
lifecycle + reserved              2 bytes  offset 414
total                           416 bytes
```

The active array remains at offset zero for a later TLS wrapper. A runtime must
place different threads' 416-byte states so they do not share writable cache
lines; the type itself does not impose universal padding. The state contains
compact IDs and bitmap/owner state only. No payload or metadata pointer, object
cache, lock, or atomic object is added to it.

All slab descriptors, local bitmaps, remote bitmaps, owner records, manifests,
and page/chunk state remain in separately mapped metadata regions. Payload
decommit cannot remove allocator bookkeeping. Neither allocation nor free uses
freed user bytes as an intrusive node.

## API and unchecked contracts

The runtime follows a prepare/consume/transition epoch. Initialization and
registration validate the complete geometry, owner domain, policy, and empty
active table once. Local allocation consumes the prepared active class lane
without repeating those proofs. An empty local bitmap is the explicit signal
for out-of-line candidate selection, remote drain, slab creation, or chunk
acquisition; successful refill prepares the next lane before returning.

Return has two intended consume tiers. A pointer in the prepared active-slab
range can use the lane's established class, anchor, owner, and local-record
preconditions directly. A non-active or cross-owner pointer uses deterministic
page-to-descriptor routing and may transition candidate or remote state. The
current explicit-context engine implements unchecked descriptor routing but not
yet the short prepared active-return tier; the preload entry-path experiment is
tracked in [preload.md](preload.md).

Fresh storage is initialized once, registered against a node-pool slot, used by
its sole owner thread, and closed only after all allocations have been returned:

```c
nalloc_small_thread_initialize(thread);
nalloc_small_thread_register(runtime, start_slot, thread);

if (!nalloc_small_allocate_unchecked(thread, layout, size, &address))
  result = nalloc_small_allocate_refill_unchecked(runtime, thread, size,
                                                   &address);

nalloc_small_deallocate_unchecked(thread, layout, address);
nalloc_small_deallocate_routed_unchecked(thread, layout, address);
nalloc_small_thread_close(runtime, thread);
```

The unchecked allocation helper requires a canonical registered state, a
nonzero size no larger than 32,768, and writable output. The unchecked return
requires a valid live exact object start in a slab owned by that same thread.
Those preconditions let the hot path omit repeated bounds, ownership, shape,
and duplicate-free checks. The cold checked return proves the descriptor page
accessible, validates owner/class/anchor and exact reciprocal slot arithmetic,
then diagnoses an invalid or duplicate local/undrained-remote return without
touching payload.
The Phase 4 routed helper preserves the local path and sends a different-owner
pointer to its external atomic remote bitmap; details and current measurements
are in [remote-active-slab.md](remote-active-slab.md).

The implementation uses unsigned `uintptr_t` for address ordering, checked
boundaries, and subtraction. `intptr_t` would not prevent overflow: signed
overflow is undefined, while the unsigned representation has defined modular
semantics and is constrained before arithmetic at checked boundaries.

## Fast paths

The common allocation attempt is:

```text
size -> generated class
active[class] -> 32-bit anchor
anchor -> external owner-local bitmap by arithmetic
ctz summary, ctz word, clear bit
user_base + page_id * page_size + slot * class_size
```

The common same-owner return is:

```text
recent slab range hit
  prepared payload base/local bitmap/shift-or-reciprocal -> set local bit
otherwise
  payload address -> page ID -> published external 8-byte descriptor
  descriptor -> class and chunk-local anchor
  generated reciprocal -> exact slot
  set bit in external owner-local bitmap
  link a non-active full-to-partial transition into the candidate chain
```

The first tier is an optional caller-owned slab mechanism used by the preload
adapter; the explicit 416-byte small-thread engine remains pointer-free. The
second tier is the complete regime-independent route and is not a repair or
revalidation pass: slab creation prepared the immutable descriptor before
publishing the payload allocation. Both tiers leave payload bytes untouched.

Both paths contain no lock, atomic operation, global write, OS call, tree/hash
lookup, retry loop, or payload dereference. The only normally modified cache
line is the selected slab's owner-local bitmap; a non-active full-to-partial
return can additionally modify the same thread's candidate-head table. Remote
writers do not modify either line. Their routed helper performs one release RMW in the
separately mapped remote record.

## Bounded refill and density policy

The cold allocation path first applies class policy to the selected slab and
the complete owner candidate chain. Occupancy changes reorder that chain by
density; allocation policy never reconstructs it by scanning the arena. While
the owner arena can grow, sparse fallback is disabled: dense partial and empty
slabs are reused, otherwise a new slab is placed in existing logical capacity.
This keeps new allocations on dense pages and lets sparse old slabs drain.

If no slab can be created and the arena owns fewer than eight chunks, one call
performs at most one claim-directory operation with a configured budget of one
through eight groups, advances its owner-only cursor, and makes at most one
slab-allocation retry in the newly acquired chunk. A busy metadata commit unit
or another unavailable shared state is skipped, never polled. VM calls remain
allowed only inside this cold transaction. At the hard eight-chunk owner
ceiling, policy may permit sparse fallback; otherwise the engine reports no
capacity.

The context owns policy values: dense-live thresholds, sparse fallback, and
claim-attempt budget. Geometry, compact-ID routing, bitmap mutation, slab
publication, and chunk claiming remain mechanisms.

## Close and failure ownership

Close is a bounded two-pass transaction over at most eight described chunks,
or 4,096 payload pages. Since the Phase 4 checkpoint it first acquire-drains
each slab's external remote words:

1. Snapshot each external descriptor/slab record without mutation. Any live
   slot, pending remote bit, or other allocation regime returns `NOT_EMPTY`;
   corruption returns `QUARANTINED`.
2. Retire the already-proven empty slab spans through indexed active-slab
   retirement, unlinking each retired record directly from its complete class
   candidate chain, then retire empty chunks from the arena tail.
3. Close the owner domain and release its registry slot. A paused publisher
   returns `RETRYABLE`; close never waits or spins.

Preflight preserves ownership and all live allocation states when it finds a
live object; it may conservatively merge remote-return bits into their owner-
local bitmaps before reaching that conclusion.
After destructive cleanup begins, any uncertain publication or cleanup boundary
retains or quarantines exact ownership instead of fabricating successful
release. If domain close has already cleared registration, the thread is reset
to its canonical inactive representation even when the registry reports
quarantine. Reinitialization is valid only for fresh storage or after completed
close.

## Verification and measured cost

At the Phase 3 checkpoint, focused GoogleTests freeze layout and lifecycle,
exercise registration and
automatic first refill, preserve payload bytes across return, reject invalid
contexts/foreign descriptors/unsupported sizes, allocate every C40 class,
preflight live close without mutation, quarantine a wrong-owner slab descriptor,
prove nonblocking close against a paused publisher, grow the one-slot class into
a second chunk, and compare 5,000 mixed random operations with an independent
live-address set. The complete 289-test
development, ASan+UBSan, and TSan suites pass. clang-format, dependency-aware
clang-tidy, dependency-free Release, and MinGW Windows x64 cross-compilation
also pass.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Generic allocate + routed local return | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| class 0 | 8.18 ns | 9.82 ns |
| class 3 | 8.19 ns | 9.82 ns |
| class 15 | 8.18 ns | 9.83 ns |
| class 39 | 8.22 ns | 9.75 ns |

Unlike the prior 5.9/7.3-ns active-slab microbenchmark, this loop includes
runtime size-to-class mapping, descriptor-address derivation and load, generic
class/anchor decoding, reciprocal slot reconstruction, and the owner-only
active/candidate branch. It still excludes TLS access, slow refill, remote free, public ABI, and
medium/large dispatch; these numbers are not allocator-wide results.

The new `small_runtime.c` object contributes 2,988/3,828 text bytes with
GCC/Clang. The snapshot helper adds 420/456 bytes to `slab.c`, and the active
helper changes its object by -16/0 bytes relative to the density checkpoint.
The complete core archive grows from 62,188/69,105 to 65,580/73,389 text bytes,
a 3,392/4,284-byte increase. The 416-byte persistent per-thread footprint is
independent of live object count.

GCC and Clang AArch64 assembly inline the complete measured allocator portion:
generated size mapping, indexed active-ID load, ordinary bitmap loads/stores,
bit scans, payload and descriptor arithmetic, descriptor load, reciprocal
multiply/shift, and local active/candidate branches. There is no allocator call, atomic
instruction, lock, VM call, retry loop, or payload load/store in that loop.

The later preload integration demonstrates that repeated descriptor discovery
was on the batch-1 dependency chain even though this isolated loop was already
small. Its 24-byte prepared lane and out-of-line dense-page fallback are
measured in [preload.md](preload.md).

Raw environment, commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-small-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-small-runtime-wsl2-aarch64.txt).

## Next boundary

Phase 4 remote-free/drain is complete in
[remote-active-slab.md](remote-active-slab.md), older-full-slab discovery in
[remote-polling.md](remote-polling.md), and stable-domain empty-only reclamation
in [abandoned-slab.md](abandoned-slab.md). Normal-signature C allocation,
process bootstrap, TLS selection, and optional interposition remain Phase 7.
