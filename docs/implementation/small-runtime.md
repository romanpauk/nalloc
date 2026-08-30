# Explicit small-runtime engine

Date: 2026-08-29

Status: implemented integration for every generated C40 class, remote returns,
and the zero-default cached/contiguous-slot Phase 7 entry contract

## Boundary and state

The small runtime is the first production composition of the previously
independent geometry, node pool, owner domain, page arena, slab, small-slabs,
and density packages. It remains an explicit-context internal engine. It does
not introduce a process singleton, a TLS model, or symbols that can interpose
GoogleTest, Google Benchmark, or sanitizer allocation.

The read-only `nalloc_small_runtime` contains five pointers and two 32-bit
words: geometry layout, node pool, VM backend, 40 canonical density policies,
the composed large runtime used by thread lifecycle reconciliation, bounded
chunk-claim attempt budget, and reserved zero. It is immutable after publication
and must outlive every registered thread using it.

Each allocator thread exclusively owns this exact pointer-free state:

```text
biased slab references           164 bytes  offset   0
circular reuse-queue tails       160 bytes  offset 164
reserved alignment word           4 bytes  offset 324
C40 density-reorder mask           8 bytes  offset 328
variable-page slab range          20 bytes  offset 336
owner domain                      80 bytes  offset 356
claim group/local cursor           6 bytes  offset 436
lifecycle + reserved               2 bytes  offset 442
tail alignment                     4 bytes  offset 444
total                            448 bytes
```

The `slab[class]` array remains at offset zero for a later TLS wrapper. A runtime must
place different threads' 448-byte states so they do not share writable cache
lines; the type itself does not impose universal padding. The state contains
compact IDs and bitmap/owner state only. No payload or metadata pointer, object
cache, lock, or atomic object is added to it.

All slab descriptors, local bitmaps, remote bitmaps, owner records, manifests,
and page/chunk state remain in separately mapped metadata regions. Payload
decommit cannot remove allocator bookkeeping. Neither allocation nor free uses
freed user bytes as an intrusive node.

## API and direct contracts

The runtime follows a prepare/consume/transition epoch. Initialization and
registration validate the complete geometry, owner domain, policy, and empty
`nalloc_small_slabs` record once. Zero initialization is itself a safe exhausted
allocation representation: slab references are biased so zero is not a page,
and the extra class-sentinel entry is also zero. Local allocation consumes
`slab[class]` without repeating those proofs or checking lifecycle state.
Empty cached and contiguous capacity triggers an out-of-line bitmap transition; total local
exhaustion triggers reuse selection, remote drain, slab creation, or chunk
acquisition. Successful refill prepares the next lane before returning.

Return has two intended consume tiers. A pointer in `slab[class]` can use the
established class, anchor, owner, and local-record preconditions directly. A
queued or cross-owner pointer uses deterministic page-to-descriptor routing and
may transition reuse or remote state. The explicit-context engine implements
direct descriptor routing; the preload adapter composes the short slab-return
tier tracked in
[preload.md](preload.md).

Fresh storage is initialized once, registered against a node-pool slot, used by
its sole owner thread, and closed only after all allocations have been returned:

```c
nalloc_thread_initialize(thread);
nalloc_thread_register(runtime, start_slot, thread);

const nalloc_class_id size_class = nalloc_size_class_map_small(size);
if (!nalloc_small_allocate_class(thread, layout, size_class, &address))
  result = nalloc_small_allocate_class_transition(runtime, thread, size_class,
                                                   &address);

nalloc_small_deallocate(thread, layout, address);
nalloc_small_deallocate_routed(thread, layout, address);
nalloc_thread_close(runtime, thread);
```

The size boundary maps a nonzero request no larger than 32,768 once. The direct
class helper and transition then require that canonical class, a registered
owner epoch, and writable output; they do not offer a second validating or
size-remapping entry point. The direct return requires a valid live exact object
start in a slab owned by that same thread.
Those preconditions let the hot path omit repeated bounds, ownership, shape,
and duplicate-free checks. The cold validating return proves the descriptor page
accessible, validates owner/class/anchor and exact reciprocal slot arithmetic,
then diagnoses an invalid or duplicate local/undrained-remote return without
touching payload.
The Phase 4 routed helper preserves the local path and sends a different-owner
pointer to its external atomic remote bitmap; details and current measurements
are in [small-slab-remote.md](small-slab-remote.md).

The implementation uses unsigned `uintptr_t` for address ordering, validating
boundaries, and subtraction. `intptr_t` would not prevent overflow: signed
overflow is undefined, while the unsigned representation has defined modular
semantics and is constrained before arithmetic at validating boundaries.

## Fast paths

The public small allocation attempt is:

```text
size -> generated class or permanent non-small sentinel
slab[class] -> biased 32-bit reference
zero -> out-of-line transition
anchor -> external owner-local bitmap by arithmetic
pop one byte-sized slot ID or advance one contiguous sequence
user_base + page_id * page_size + slot * class_size
```

Consumable-slot exhaustion publishes at least four contiguous backing slots or
extracts up to 21 fragmented IDs out of line using `ctz`; slab exhaustion
enters the existing class-specific refill. An
unregistered thread reaches registration by the same zero-reference transition,
so the hot function has no separate uninitialized/inactive/registered branch.

The common same-owner return is:

```text
recent slab range hit
  slab payload base/local bitmap/shift-or-reciprocal -> set local bit
otherwise
  payload address -> page ID -> published external 8-byte descriptor
  descriptor -> class and chunk-local anchor
  generated reciprocal -> exact slot
  set bit in external owner-local bitmap
  set the reuse-queue density-reorder bit
```

The first tier is an optional caller-owned slab mechanism used by the preload
adapter; the explicit 448-byte `nalloc_thread` engine remains pointer-free. The
second tier is the complete regime-independent route and is not a repair or
revalidation pass: slab creation publishes the immutable descriptor before
publishing the payload allocation. Both tiers leave payload bytes untouched.

Both paths contain no lock, atomic operation, global write, OS call, tree/hash
lookup, retry loop, or payload dereference. The only normally modified cache
line is `slab[class]` owner-local bitmap; a queued return can additionally
modify the same thread's reuse-queue reorder mask. Remote
writers do not modify either line. Their routed helper performs one release RMW
in the separately mapped remote record.

## Bounded refill and density policy

The cold allocation path first applies class policy to `slab[class]` and the
complete owner reuse queue. Occupancy changes reorder that queue by
density; allocation policy never reconstructs it by scanning the arena. Full
other slabs remain queued. Normal refill inspects at most four queued slabs from
`remote_poll_page`, or one
complete shorter cycle, and advances the ID after each visit. It drains remote pending even when
the same slab already has sparse local capacity, so density policy cannot
hide later returned capacity. While
the owner arena can grow, sparse fallback is disabled: dense partial and empty
slabs are reused, otherwise a new slab is placed in existing logical capacity.
This keeps new allocations on dense pages and lets sparse old slabs drain.

If no slab can be created and the arena owns fewer than eight chunks, one call
performs at most one claim-directory operation with a configured budget of one
through eight groups, advances its owner-only cursor, and makes at most one
slab-allocation retry in the newly acquired chunk. A busy metadata commit unit
or another unavailable shared state is skipped, never polled. VM calls remain
allowed only inside this cold transaction. At the hard eight-chunk owner
ceiling, production policy permits the existing sparse fallback so published
free slots are consumed before the engine reports no capacity. Mechanism tests
retain a disabled-policy case to prove that the choice remains explicit.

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
2. Retire the already-proven empty slab spans through indexed small-slabs
   retirement, unlinking each retired record directly from its complete class
   reuse queue, then retire empty chunks from the arena tail.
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
prove nonblocking close against a paused publisher, grow the then-one-slot
largest class into a second chunk, and compare 5,000 mixed random operations
with an independent live-address set. The complete 289-test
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

Unlike the prior 5.9/7.3-ns small-slabs microbenchmark, this loop includes
runtime size-to-class mapping, descriptor-address derivation and load, generic
class/anchor decoding, reciprocal slot reconstruction, and the owner-only
slab/queued branch. It still excludes TLS access, slow refill, remote free, public ABI, and
medium/large dispatch; these numbers are not allocator-wide results.

The new `small_runtime.c` object contributes 2,988/3,828 text bytes with
GCC/Clang. The snapshot helper adds 420/456 bytes to `slab.c`, and the slab
helper changes its object by -16/0 bytes relative to the density checkpoint.
The complete core archive grows from 62,188/69,105 to 65,580/73,389 text bytes,
a 3,392/4,284-byte increase. At that checkpoint the persistent per-thread
footprint was 416 bytes and remained independent of live object count; the
later biased-reference plus variable-page checkpoint was 432 bytes. The
resulting composed thread is 456 bytes after adding the 20-byte variable-slot
large state; `nalloc_small_slabs` and its hot offsets are unchanged.

GCC and Clang AArch64 assembly inline the complete measured allocator portion:
generated size mapping, indexed slab-ID load, ordinary bitmap loads/stores,
bit scans, payload and descriptor arithmetic, descriptor load, reciprocal
multiply/shift, and local slab/queued branches. There is no allocator call, atomic
instruction, lock, VM call, retry loop, or payload load/store in that loop.

The later preload integration demonstrates that repeated descriptor discovery
was on the batch-1 dependency chain even though this isolated loop was already
small. Its 24-byte bound lane and out-of-line dense-page fallback are
measured in [preload.md](preload.md).

Raw environment, commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-small-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-small-runtime-wsl2-aarch64.txt).

## Next boundary

Phase 4 remote-free/drain is complete in
[small-slab-remote.md](small-slab-remote.md), older-full-slab discovery in
[remote-polling.md](remote-polling.md), and stable-domain empty-only reclamation
in [abandoned-slab.md](abandoned-slab.md). Normal-signature C allocation,
process bootstrap, TLS selection, and constrained startup interposition are now
implemented in Phase 7. Loader lifecycle and automatic thread teardown remain
compatibility work.
