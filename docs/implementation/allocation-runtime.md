# Explicit-context allocation runtime

Date: 2026-08-26

Status: three policy regimes over one shared 16-MiB page-container source;
cached/contiguous-slot small, variable-range medium/large, metadata-only
usable-size lookup, counter-free statistics, and Linux normal-signature symbols
are integrated

## Boundary

`nalloc_allocation_runtime` is a 24-byte immutable composition root containing
only pointers to the small runtime, shared variable-page runtime, and generated
allocation-policy record. Canonical construction proves that both mechanisms
use the same geometry and VM backend. It adds no global, per-thread, per-page,
or per-allocation state.

The explicit caller supplies a registered 448-byte `nalloc_thread`: 336 bytes
of small slab/reuse-queue state, one 24-byte variable-range cursor/FIFO
record, the 80-byte stable owner domain, eight bytes of bounded
claim/lifecycle state, and four bytes of tail alignment. The same owner token
governs all three slot regimes.

This is an internal integration boundary, not a normal-signature allocator
API. It deliberately does not bootstrap process state, select TLS, interpose
`malloc`, or define loader/teardown behavior.

## Allocation

The trusted hot entry requires a canonical runtime, a registered thread,
nonzero size, power-of-two alignment, and nonnull output. It performs generated
policy routing inline. A small-slab hit is:

```text
size/alignment -> class
active page ID
local bitmap word
ctz and clear
page/class address arithmetic
```

The class-routed slab helper avoids repeating size-to-class mapping after the
policy has already selected the aligned class. It is also the mechanism needed
by a later fixed-class C++ path. Medium and large policy routes consume the
classified page count from the same active contiguous range, regardless of
exact request size.
Insufficient remaining pages, container preparation, and failed small
allocation use shared out-of-line transitions.

### Portable cross-form handoff

Small and variable children already return exact pages to the same container
bitmaps. Cross-form handoff therefore changes which child reserves a range; it
does not convert a typed arena. It is not a `free()` action and does not depend
on a platform pressure source.

Before entering variable policy, the allocation transition drains and retires
empty small slabs so their exact page ranges are selectable. Before the first
small refill of an epoch, the page-slot mechanism owns one bounded FIFO pass composed
from existing remote drain, complete-empty proof, and retained-extent
reclamation. Allocation policy supplies these limits:

```text
FIFO entries inspected per small transition       4
container pages drained per small transition  4,096
complete extents reclaimed per transition          4
```

The page budget covers every container whose return metadata is drained, not
only containers eventually reclaimed. A larger entry may be moved to the FIFO
tail after its marker and terminal tail are checked, but its segment metadata
is not scanned. A live drained entry is likewise returned to the tail. Only a
page-map-proved-empty entry is retired and offered to the exact reclamation
transaction. An unavailable exact claim is skipped; uncertain VM work retains
the transaction's quarantine and cleanup ownership.

The one-container reuse floor prefers a container that has not received
huge-page preference. Queue age cannot identify that container because bounded
variable allocation searches may rotate live FIFO entries. The first medium
container receives best-effort `AVOID_HUGE` advice before its first payload
touch, while following medium containers and all large containers receive
`PREFER_HUGE`. On Linux this explicit sparse VMA boundary prevents later
commit/decommit merging from erasing the dense containers' transparent-huge-
page policy. The mechanism is expressed through the portable VM backing-policy
interface; unsupported advice remains a successful allocation with no assumed
backing geometry.

The registered owner is the sole writer of the current/FIFO and container-
policy lines and exact page maps. Existing remote writers still publish only to isolated remote
bitmap lines; the pass uses their existing acquire drain. It adds no persistent
metadata, wait, atomic operation, or payload access. Repeated allocation and
every free path remain unchanged. At the production limits one invocation is
`O(4,096 pages + 4 entries)` with at most four extent reclamations; backing advice
occurs only during a separate cold container-preparation transition. Complete
close and maintenance retain their separate 386,560-container ceiling.

The header retains that inline trusted helper for future fixed-class C++ use.
Generic C-semantic wrappers instead call one noinline registered-thread symbol,
so `calloc` and both `realloc` allocation edges do not clone the complete
policy/small-slabs machinery. The validating allocator validates context once and
then calls the same symbol. This is an explicit code-size choice, not an added
policy layer.

All page-range requests use generated extent classes only when the shared cursor
exhausts. Medium policy retains its 2-MiB target input and large policy supplies
16 MiB, but the common shared-provider minimum is 16 MiB. Only exhaustion
derives and claims another extent. Shared claim contention is therefore outside
the repeated path.

The validating boundary validates complete contexts and normalizes size zero to
one byte. It rejects zero/non-power-of-two alignment and size or alignment
above the generated 1-GiB ceiling without changing output. Later
`aligned_alloc` and `posix_memalign` semantics impose their distinct rules above
this generic alignment-aware operation as described below.

## Free and usable size

Valid-pointer free derives the dense page descriptor arithmetically and
dispatches on its low-bit kind tag. Slab free uses the existing same-owner
local return or isolated remote release RMW. Medium free rewinds the owner
cursor on a LIFO return, otherwise publishing an external owner or remote
returned-start bit. Large free uses the same pattern: an exact same-owner LIFO
return rewinds the active cursor, while an older local run sets one owner-local
returned-start bit in the start segment and remote free publishes one isolated
release OR.
Null is an OK no-op. No route reads or writes payload bytes; logical free does
not perform a VM operation.

The defensive free first proves that the descriptor metadata page is ready and
then invokes the regime's exact-base validation. It returns the existing
bounded `RETRYABLE`, `QUARANTINED`, or failure outcome rather than hiding it.
The eventual void C `free` wrapper must define retry/progress handling before
normal-signature export; this checkpoint does not silently lose a medium remote
return.

Usable-size lookup is a validating, metadata-only operation:

- slabs return the generated class stride after exact slot-start validation;
- medium slot slab and large runs return their exact page-rounded span after
  exact-base and slot-range descriptor validation; the large check additionally
  proves extent-partition membership.

The caller must synchronize allocation lifetime with usable-size inspection,
as required for any valid live-pointer query. Output remains unchanged on
failure. Slab liveness is a caller contract because reading an owner-local
bitmap from an unrelated thread would violate the one-writer design merely to
diagnose an otherwise invalid query.

## `calloc` and `realloc`

Both semantic operations have a trusted registered-thread path and a cold
validating path. The validating path proves the complete runtime/thread context and,
for a nonnull `realloc` input, the exact live allocation base before entering
trusted arithmetic. Failure never changes the caller's output address.

`calloc` checks `count * size` even on the trusted path because multiplication
overflow is a C API property, not merely input hardening. It also rejects a
nonoverflowing product beyond the generated large ceiling before route
consumption. `realloc` and the aligned semantic adapters enforce the same
ceiling while preserving the old allocation/output. A zero product is
normalized to one byte. After complete allocation publication, one arithmetic
descriptor load determines physical zero state:

- a slab allocation always clears the requested user-visible bytes because a
  page-level zero fact cannot describe reuse of an individual slot;
- a newly published medium or large slot range may skip
  clearing only while its external live descriptor proves the complete
  allocation lifetime fresh and zeroed;
- retained medium/large storage has the zero bit cleared during retirement, so
  later `calloc` clears it even if the previous caller happened not to write.

The zero bit is therefore a temporal publication proof, not a promise that
live user memory remains zero. No normal allocation/free operation accesses
payload; `memset` is performed solely for caller-visible `calloc` behavior.

`realloc(NULL, size)` delegates to registered allocation, and a zero new size
logically frees the old object and publishes null only after successful free.
An exact live allocation whose new size remains in the same slab class or
medium page count returns the same address without touching payload. A
same-owner medium-to-medium page-count change first attempts the external
adjacent-suffix transaction described in
[medium-runtime.md](medium-runtime.md). Busy adjacency is `UNAVAILABLE` and
falls through to moving allocation; safe transaction failure preserves the old
shape. Otherwise realloc allocates first, copies the old metadata-derived
usable capacity, and only then frees the old allocation. Allocation failure
leaves the old allocation and output unchanged.
If retiring the old allocation fails, the new unpublished allocation is rolled
back; an uncertain rollback reports its stronger cleanup outcome instead of
publishing either address.

Small/medium/large trusted capacity lookup is one dense descriptor load plus
class or page-count arithmetic. No allocation header or payload metadata is
introduced.

## Aligned C semantics

The two explicit-context aligned operations deliberately share allocation
routing but not semantic validation:

- `aligned_alloc(alignment, size)` accepts a nonzero power-of-two alignment and
  requires `size` to be an exact multiple. Fundamental alignments below pointer
  size remain valid because ordinary allocation already provides stronger
  alignment. The power-of-two multiple check is `size & (alignment - 1)`, not a
  division.
- `posix_memalign` accepts any size but requires alignment to be both a
  power-of-two and a multiple of `sizeof(void *)`. A future normal-signature
  adapter will place the output argument first and map semantic invalidity to
  `EINVAL`; this internal compact result remains consistent with other runtime
  operations.

Both normalize a zero size to one byte only after validating the API rule. A
syntactically valid request above the generated 1-GiB size/alignment ceiling is
`UNSUPPORTED`, not malformed, so the future public adapter can map it as an
allocation failure. Every invalid, unsupported, or failed call leaves output
unchanged.

Power-of-two alignment through one native page uses the generated compatible
C40 class or medium page range. Larger alignment uses a large active slab
whose cold extent class selection and hot cursor adjustment preserve the requested
alignment. No prefix header or payload metadata is added.
Trusted wrappers validate the public semantic dimensions and tail-call the one
shared registered allocator. Checked wrappers first validate complete runtime
and thread context.

## Ownership and progress

The dispatcher adds no lock, spin loop, atomic counter, cache line, pointer in
payload, or metadata field. It delegates mutation to existing mechanisms:

| Route | Common mutable state | Progress |
|---|---|---|
| Small allocation/local free | caller-owned active/local bitmap lines | bounded, no atomic |
| Small remote free | isolated remote bitmap word | one release RMW |
| Medium allocation/local free | active slab cursor and owner line | one capacity branch, bounded owner-local work |
| Medium remote free | isolated target slab remote line | one release RMW |
| Large allocation/local free | active cursor/start descriptor and owner return line | bounded owner-local work |
| Large remote free | isolated start-segment remote line | one release RMW |
| Large transition | independent claim group and external container heads | bounded lock-free claim/retire |

All VM calls remain on refill/allocation slow paths. A failed transaction
preserves its regime's exact rollback or quarantine ownership and changes the
user address only after complete publication.

## Verification and footprint

GoogleTest integration covers all three generated regimes, zero normalization,
aligned small requests, multiplication overflow, fresh and retained zeroing,
in-capacity and cross-regime moving resize, content preservation, failed-resize
old-object preservation, null/zero realloc behavior, malformed contexts and
interior pointers, the distinct C/POSIX alignment rules, exact alignment in all
three regimes, unsupported ceilings, unchanged outputs, page-rounded usable
size, and cross-thread small/medium/large free. Existing regime tests retain the
protected-payload, transaction-failure, contention, abandonment, and randomized
model coverage below the dispatcher.

The measurement paragraphs below record the earlier explicit-context
integration checkpoints. Exact-run medium resize and its mechanism-size delta
are historical because that production path was removed. Current slot-based
medium and large measurements and code-size evidence are owned by
[slab.md](slab.md) and [page-slot.md](page-slot.md), with raw
historical fixed-slot fixed-slot large evidence in
[`2026-08-26-prepared-large-unit-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-prepared-large-unit-slab-wsl2-aarch64.txt).
Current variable-large Release footprint and assembly evidence are in
[`2026-08-27-variable-large-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt).

On the WSL2 AArch64 Release host, the composed small allocate/free benchmark
measured GCC medians of 12.9--14.3 ns across 16 bytes through 32 KiB. The
existing direct small-runtime routed lifecycle measured roughly 11.5--12.9 ns
in the adjacent run, so generated routing plus regime dispatch currently costs
about 1--2 ns on the stable cases. Clang medians were 14.4--16.7 ns in a noisy
run and must be rerun on a quiet host before using the difference as a gate.

Checked metadata-only usable-size medians were 109/155/170 ns with GCC and
106/147/170 ns with Clang for slab/medium/large examples. These deliberately
include complete context validation; they are not a proposed hot direct
`malloc_usable_size` cost.

The earlier allocation/free dispatcher object contributed 2,180 bytes of GCC
or 2,284 bytes of Clang executable sections. With shared registered allocation,
`calloc`, `realloc`, and their validating boundaries, it now contributes 3,548
bytes with GCC and 3,736 bytes with Clang: deltas of 1,368 and 1,452 bytes. No
metadata or context grows. Sharing one allocation copy removed 1,124 GCC
executable bytes from the first correct but mechanically duplicated version.

On the same Release host, GCC medians for trusted retained `calloc` were 12.3
ns at 64 bytes, 469 ns at 32,769 bytes, and 10,127 ns at 1,048,577 bytes.
In-capacity `realloc` measured 1.54/1.56 ns for slab/medium and 53.7 ns for the
large versioned-head path. Moving a 64-byte allocation to 1,024/32,769/1,048,577
bytes measured 883/1,094/1,464 ns. Clang medians were 12.9/581/10,100 ns,
1.93/1.88/42.5 ns, and 983/1,188/1,596 ns respectively. These are
explicit-context mechanism numbers, not public-ABI or competing-allocator
results.

The aligned semantic boundary raises the complete runtime object to 3,964 GCC
and 4,132 Clang executable bytes, deltas of 416 and 396 bytes over the
`calloc`/`realloc` checkpoint. Trusted `aligned_alloc`/`posix_memalign` wrappers
are 56/56 bytes with GCC and 56/52 bytes with Clang; no context or metadata
grows.

GCC lifecycle medians for slab/page-range/over-page-aligned large samples were
12.8/267/209 ns for `aligned_alloc` and 12.9/279/232 ns for POSIX semantics.
Clang measured 13.8/301/227 ns and 14.1/317/231 ns. The samples include the
existing allocation/free mechanisms, not only semantic validation. AArch64
inspection confirms both compilers use bit tests rather than division for the
C size-multiple rule and tail-branch into the one registered allocation copy.

AArch64 inspection shows small/medium in-capacity resize doing the arithmetic
descriptor load, kind classification, class-stride or page-count derivation,
comparison, and unchanged-address publication without an atomic, lock, OS
call, payload access, tree, or hash lookup. The shared registered allocation
symbol contains the only generic C copy of policy mapping and active-bitmap
allocation before its out-of-line refill edge.

The retired exact-run medium-resize dispatch raised the then-current runtime
object to 4,212/4,468 bytes
of GCC/Clang executable sections, a 248/336-byte delta over the aligned
checkpoint. The complete mechanism delta, including reusable exact bitmap
claim, descriptor replacement, page-arena composition, and run-head shape
publication, was 3,316/3,232 archive text bytes with unwind tables. No context or
metadata structure grows. Same-page-count medium realloc remains on the
capacity branch and measures 1.83/2.17 ns in the recorded GCC/Clang rerun;
retained physical grow+shrink pairs are recorded in
[medium-runtime.md](medium-runtime.md).

Commands and raw observations are in
[`benchmark-results/2026-08-25-allocation-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-allocation-runtime-wsl2-aarch64.txt).
The semantic-operation results and footprint delta are in
[`benchmark-results/2026-08-25-calloc-realloc-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-calloc-realloc-wsl2-aarch64.txt).
Aligned-operation results are in
[`benchmark-results/2026-08-25-aligned-allocation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-aligned-allocation-wsl2-aarch64.txt).
Medium-resize results are in
[`benchmark-results/2026-08-25-medium-resize-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-medium-resize-wsl2-aarch64.txt).
The separate cold statistics scopes and costs are in
[allocation-statistics.md](allocation-statistics.md).

## Next boundary

The first Phase 6 exact owner-retained decommit transaction is in
[retained-reclamation.md](retained-reclamation.md), and its compact bounded
owner selection is in [retention-policy.md](retention-policy.md). Continue with
the validating explicit owner hook in
[runtime-reclamation.md](runtime-reclamation.md), then process scheduling and
RSS/reuse/refault policy selection, using exact snapshots as validation rather
than adding mandatory operation counters. Normal-signature symbols, implicit
process bootstrap, and TLS now remain scoped to the constrained Phase 7 target.
Variable large runs reuse active tails and exact LIFO returns; non-LIFO
rollover and container-retention policy remain the next measured boundary
rather than a head-resize protocol.
