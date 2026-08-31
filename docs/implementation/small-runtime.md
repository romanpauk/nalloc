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

The read-only `nalloc_small_runtime` contains six pointers and two 32-bit
words: geometry layout, node pool, its directly prepared node-maintenance
record, VM backend, 40 canonical density policies, the composed large runtime
used by thread lifecycle reconciliation, bounded chunk-claim attempt budget,
and reserved zero. The maintenance pointer avoids resolving the complete node
pool merely to learn that no request exists. The runtime is immutable after
publication and must outlive every registered thread using it.

Each allocator thread exclusively owns this exact pointer-free state:

```text
biased slab references           164 bytes  offset   0
circular reuse-queue tails       160 bytes  offset 164
reserved alignment word           4 bytes  offset 324
C40 density-reorder mask           8 bytes  offset 328
variable-page slab range          24 bytes  offset 336
owner domain                      80 bytes  offset 360
claim group/local cursor           6 bytes  offset 440
lifecycle + reserved               2 bytes  offset 446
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
`slab[class]` without repeating those proofs or checking lifecycle state. Only
after prepared allocation state is exhausted does the common regime transition
relaxed-load the prepared maintenance request word. No final request returns
immediately. A published request transfers to the out-of-line owner maintenance
boundary before refill; see [node-maintenance.md](node-maintenance.md).
That requested boundary first reconciles the complete variable-container chain,
drains external slab remote-return words, and retires at most one proved-empty
slab per class before observing ordinary retained pages. The pass is owner-only,
metadata-only, and described in
[owner-cache-retirement.md](owner-cache-retirement.md). Empty cached and
contiguous capacity triggers an out-of-line bitmap transition; total local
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
free slots are consumed before the engine reports no capacity. Before that
fallback, a metadata-only release-one boundary inspects at most the 40 current
slab references, acquire-drains the external remote word for each present
candidate, releases the first proved-empty slab to the owner's page bitmap,
retries the requested class once, and stops. It does not walk reuse queues,
decommit payload, acquire a chunk, or perform complete cache maintenance. Thus
a class change can consume retained pages already owned by the thread instead
of failing at the arena ceiling, while allocation pays only for enough repair
to prepare the requested capacity. Mechanism tests retain a disabled-policy
case to prove that the sparse fallback choice remains explicit.

The context owns policy values: dense-live thresholds, sparse fallback, and
claim-attempt budget. Geometry, compact-ID routing, bitmap mutation, slab
publication, and chunk claiming remain mechanisms.

### Dense growth after the first chunk

The first ordinary chunk owned by a thread remains sparse and demand-committed;
this protects one-object and batch-one working sets. If sustained small demand
exhausts that chunk and claims a second or later ordinary chunk, the cold refill
retains the complete newly acquired chunk before creating its first slab. One
owner-only transaction claims all 512 page bits, establishes the external
descriptor page, issues at most one whole-range payload commit, publishes all
pages `RETAINED`, returns the bits, and hands the already derived first page to
best-effort huge-page advice. Slab creation then consumes retained pages without
another payload commit. If the arena later returns to zero chunks, its next
first chunk again uses the sparse policy.

This is a prepare/consume boundary: structural checks, fallible metadata work,
payload VM work, and backing advice finish before any object is returned. The
existing slab bitmap path then consumes the chunk normally. Repeated malloc,
same-owner free, and remote free gain no instruction, atomic, lock, OS call, or
payload access. There is no additional state: the policy uses the arena's
existing chunk count and the acquired entry returned by the claim transaction.

On the five-repetition WSL2 AArch64 Release comparison, the one-way
medium-to-small case falls from 5,909.604 to 2,381.951 ns/pair and from 4,241 to
664 timed minor faults; cleanup RSS is unchanged at 21,312 KiB.
The eight-round alternating case remains at 248 faults and changes from
1,164.142 to 1,078.165 ns/pair with 21,304-KiB cleanup RSS. A touched 32-KiB
batch-one case remains sparse at 5.054 ns/pair, zero faults, and 1,816-KiB
cleanup RSS. These results select full-chunk retention only after first-chunk
exhaustion; they do not justify eagerly committing the initial chunk.

The first implementation incorrectly reused the complete maintenance pass at
this boundary. In a phase that filled all eight chunks with 128 empty upper-
small slabs and then requested 512 64-byte objects, that version retired all
128 slabs and measured about 85--89 ns per pair. Releasing exactly one empty
current slab instead measures a 9.375-ns median, versus 13.086 for jemalloc,
13.867 for system malloc, and 14.648 for mimalloc in five fresh Release
processes. Nalloc RSS remains flat through the second phase at an 18,696-KiB
median, slightly below jemalloc's 18,960 KiB but above system/mimalloc's roughly
3.1/3.3 MiB because this mechanism deliberately reuses rather than decommits
the old physical pages. The focused primitive itself measures 488/487-ns
median wall time when the empty current is class 0/39; setup is paused.

The final GCC DSO grows by 312 aggregate text bytes over the pre-change build;
the release-one helper is 160 bytes and the complete small transition grows by
104 bytes. Clang grows by 304 aggregate text bytes and emits 180 helper bytes.
Public `malloc`/`free`, 472-byte TLS, BSS, and every hot path are unchanged.
Raw commands, samples, RSS, compiler versions, and footprint output are in
[`2026-08-31-small-release-one-final-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-release-one-final-wsl2-aarch64.txt)
and
[`2026-08-31-small-release-one-mechanism-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-release-one-mechanism-wsl2-aarch64.txt).

## Portable small-to-variable phase boundary

The first medium or large transition starts from the same zero/exhausted
variable-container state used at thread registration. If that cold boundary
finds ordinary owner chunks, it invokes the existing owner maintenance pass
once, then applies the existing retention policy only to complete 512-page
retained chunks. There is no timer, RSS probe, Linux pressure source, new flag,
or per-free counter. A later variable container uses its already prepared
cursor and never repeats this work.

The owner pass drains external remote returns and consumes consecutive empty
current/queue-head chains in linear time across 40 classes and at most 4,096
owner pages. A live small object prevents its slab and chunk from becoming a
complete retained reclaim candidate. Physical reclamation uses the existing
failure-atomic owner transaction with a zero retained-page target, 4,096-page
hard cap, 512-page minimum run, and eight-call ceiling. It performs no payload
access. The owner alone mutates all selected slab, arena, and descriptor state;
the VM backend may decommit at most eight whole chunks.

On the WSL2 AArch64 phase workload, 11 fresh Release repetitions put nalloc at
a 7.877-microsecond median per pair (3.981--32.325 microseconds), versus 23.127
for jemalloc, 26.445 for system malloc, and 28.397 for mimalloc. Nalloc has 681
minor faults versus about 16,500 and a 68,384-KiB median peak RSS, slightly
below system/mimalloc and 16.5 MiB below jemalloc. This is a synthetic
all-small-empty phase and THP latency is visibly variable; a live-small test
proves the conservative nonempty case preserves the live payload and its slab.

Together with the shared slow-dispatch outlining and linear close
consolidation, the final GCC DSO is only 120 aggregate text bytes larger than
the preceding group-summary/medium-geometry checkpoint. Public `malloc` and
`free` remain 456/212 bytes; TLS, BSS, and allocator metadata are unchanged.
Raw results are in
[`2026-08-31-portable-phase-reclaim-11x-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-phase-reclaim-11x-wsl2-aarch64.txt)
and
[`2026-08-31-shared-slow-dispatch-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-shared-slow-dispatch-comparison-wsl2-aarch64.txt).
Final GCC/Clang footprint, assembly inspection, sanitizer, tidy, dependency-free,
and Windows cross-build evidence is in
[`2026-08-31-portable-density-phase-mechanism-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-portable-density-phase-mechanism-wsl2-aarch64.txt).

## Close and failure ownership

Close is a bounded two-pass transaction over at most eight described chunks,
or 4,096 payload pages. Since the Phase 4 checkpoint it first acquire-drains
each slab's external remote words:

1. Snapshot each external descriptor/slab record without mutation. Any live
   slot, pending remote bit, or other allocation regime returns `NOT_EMPTY`;
   corruption returns `QUARANTINED`.
2. Retire the already-proven empty slab spans by consuming each class's
   current/queue-head chain once, then retire empty chunks from the arena tail.
   Work is linear in described pages plus governed slabs; close no longer scans
   descriptors and performs a growing queue search for every slab.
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
resulting composed thread at that historical checkpoint was 456 bytes. The
current 24-byte variable-slot state uses former end padding, so the composed
thread is now 448 bytes; `nalloc_small_slabs` and its hot offsets are unchanged.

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
