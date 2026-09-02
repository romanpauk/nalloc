# nalloc architecture

Status: Linux allocator integration with cached/contiguous-slot small and one
shared variable-page-slot runtime for medium/large policy routes; complete
synthetic allocator comparison measured, while application workloads,
default/automatic node-budget policy and pressure integration remain, 2026-08-31

This document defines the architecture to implement. It makes concrete initial
choices while treating tuning decisions as hypotheses. Incremental delivery and
acceptance gates are in [roadmap.md](roadmap.md).

## 1. Repository findings and project constraints

At initial design time the repository contained one commit and a two-line
README, so there were no pre-existing implementation conventions to preserve.
The repository now has the Phase 0 CMake, quality, test, benchmark, and reporting
foundation, isolated Phase 0A experiments, the complete Phase 1 and Phase 2
production mechanisms, the Phase 3 explicit-context small-runtime engine, and
the complete Phase 4 remote-free/thread-lifecycle mechanisms, and the Phase 5
explicit-context three-regime runtime through validating allocation, `calloc`,
`realloc`, `aligned_alloc`, and POSIX-alignment
semantics, followed by the first Phase 6 owner-exclusive eager payload
reclamation transaction, bounded retention-selection policy, and initial
real-runtime immediate/delayed RSS, refault, phase-churn, THP-collapse,
full-owner retained-ceiling, and targeted pageout evidence.
The stateless aggregate node retained-page planner now accounts for ordinary
owners and the shared extent pool exactly once, and the node has a
generation-tagged lock-free request/report transport, owner safe-point
invocation, conservative report collection, and concurrent shared-pool
observation. Stateless bounded coordinator scheduling is also implemented;
the checked single-node process composition and non-waiting Linux manual purge
entry point now invoke it. Requested owner safe points also reconcile the
owner's complete page-container chain, drain remote slab returns, and
retire proved-empty slabs before reporting retention. Default targets,
multi-node publication, and pressure policy remain later Phase 6 work.
The current implementation boundary is tracked in
[roadmap.md](roadmap.md); experiment code is evidence, not a production
allocator API.

The CMake conventions are based on `~/projects/latte/cmake`: target-scoped
settings, CMake presets, CTest, and aggregate `format`, `check-format`,
`check-tidy`, and `check` targets. The Latte modules must be adapted, not copied
blindly. nalloc needs both `C_CLANG_TIDY` and `CXX_CLANG_TIDY`, and its throwing
C++ allocation adapter cannot inherit application-wide `-fno-exceptions`.

### 1.1 Language boundary

Allocator mechanisms and policy are C17. The core uses only nonallocating C
runtime facilities plus isolated platform APIs and never calls libc allocation.
C keeps atomics, layout, ABI, and code generation visible and directly satisfies
the portable C core requirement.

The C++17 layer is first-class but narrow:

- no RTTI, STL containers, iostreams, or hidden allocation in allocator code;
- no exceptions in normal mechanisms;
- exception support only in the translation unit implementing throwing global
  `operator new` and `operator new[]`;
- templates specialize by size class, never arbitrary user type;
- GoogleTest and Google Benchmark may use full C++ in test-only code.

GoogleTest and Google Benchmark are present from the first buildable commit and
pinned to reviewed versions. C mechanisms are tested through C++ fixtures. This
does not move production mechanisms into C++.

## 2. Architectural thesis

nalloc trades some generality and virtual-address space for five properties:

1. Payload-to-metadata lookup is arithmetic.
2. No allocator state or pointer is stored in a payload page.
3. A local fast-path cache line normally has one writer.
4. Pages are assigned prospectively to keep live objects physically dense.
5. Steady-state allocator synchronization does not wait for another allocator
   thread to release a lock.

Target small-allocation paths:

```text
malloc, slab[class] has space
  size -> class
  TLS slab[class] page ID
  owner-local bitmap word
  ctz and clear
  base + slot * stride

same-owner free
  pointer -> dense page descriptor
  descriptor -> slab anchor and owner
  slot arithmetic
  set owner-local bitmap bit

remote free
  pointer -> dense page descriptor
  descriptor -> slab anchor and slot
  atomic fetch_or on remote bitmap word
```

These paths contain no locks, OS calls, trees, hash tables, payload headers, or
payload freelist accesses. Allocation and same-owner free perform no atomic
operation. Remote free normally performs one atomic read-modify-write. These are
budgets, not promises; generated assembly and counters are release gates.

### 2.1 Mechanism vocabulary

The implementation uses these nouns consistently:

- A **page slot** is a variable-count allocation of contiguous native pages
  inside a page container. Medium and large request policies both allocate page
  slots; page slot is therefore a mechanism, not a size regime.
- A **page container** is an owner-governed page range from which page slots or
  fixed-slot small slabs are reserved.
- An **extent** is a chunk-aligned virtual backing allocation that supplies one
  page container. A dedicated request may consume its extent through one page
  slot, but the extent remains backing rather than a second allocation regime.
- An **extent class** is one generated size/alignment class used to acquire an
  extent. It is independent of the small-allocation size classes.
- **Small**, **medium**, and **large** name allocation-policy regimes only. They
  do not name backing structures, metadata planes, cursors, or runtime fields.

`slab[class]`, `page_slots`, `reuse_head`, and `remote_poll_page` name the data
that the owner actually uses. The implementation does not introduce parallel
names based on whether the same data is active, current, prepared, selected, or
ready.

### 2.2 Progress contract

The production allocator has no mutex or spinlock in its allocation,
deallocation, page-acquisition, ownership-transfer, or reclamation mechanisms.
On supported 64-bit targets, every atomic width used by those mechanisms must
report lock-free operation. A target that cannot provide the required atomics
may use a separately documented blocking fallback, but must not advertise the
lock-free configuration.

The guarantees are deliberately scoped:

| Operation | Target progress |
|---|---|
| owner-local small allocation/free with `slab[class]` | bounded, no atomic |
| owner-local page allocation within an owned chunk | bounded, no atomic |
| remote slab/run return | lock-free |
| available-chunk claim/return | lock-free |
| abandoned-owner adoption | lock-free |
| VM reserve, commit, discard, decommit, and page faults | may block in the OS |

Thus a public allocation served from already provisioned allocator memory uses
lock-free allocator synchronization. A call that must enter the VM backend is
not claimed to be nonblocking: portable operating-system APIs and page faults
provide no such guarantee. Reclamation is never a prerequisite for another
thread to use already available memory; if VM capacity or safely available
chunks are exhausted, allocation fails instead of waiting for an owner.

Lock-free means system-wide progress, not bounded per-thread completion. CAS
retry is permitted when a competing operation succeeds. Polling a state owned
by a paused thread is not permitted. A thread encountering an initializing or
retiring unit skips it and searches elsewhere. A paused thread may temporarily
strand its exclusively owned capacity, but cannot block use of other capacity.
Debug snapshots are quiescent or explicitly weakly consistent and are not part
of the allocation progress guarantee. The implemented Phase 5 statistics calls
choose exact quiescent scopes: one registered owner for ordinary chunks and the
complete fixed extent partition for shared extents.

## 3. Non-negotiable invariants

### 3.1 Payload isolation

No allocator metadata or allocator pointer is stored in any page made available
as user payload, including free objects. A freed slot is never a freelist node,
next pointer, encoded pointer, or bitmap host.

Payload is accessed only for user-visible semantics such as `calloc` zeroing,
`realloc` copying, or explicitly enabled debug filling. Normal `free(p)` does
not touch payload for bookkeeping.

### 3.2 Ownership and sharing

- Mutable local slab state has exactly one owner thread.
- Local malloc/free writes only that owner's TLS and owner-local slab lines.
- Remote writers modify only an explicitly shared remote bitmap line.
- Remote writers never modify or read the owner-local hot line.
- An owned slab's owner token does not change while it has live objects.
- Page bitmaps and run summaries in an owned chunk have exactly one writer.
- A live owner's chunk is never stolen merely because that owner is paused.
- An available chunk is claimed by one successful atomic transition before its
  page bitmap can be modified.
- Live-slab migration is excluded from the baseline.

### 3.3 Allocation state

- Every slab slot is exactly one of locally available, remotely returned but not
  drained, or live.
- A valid bit cannot be locally available and remotely returned simultaneously;
  debug drains assert this.
- A remote bit cannot be lost if remote free races with drain.
- A slab is empty only after all valid local bits are set and all remote words
  have been drained and observed empty.
- Descriptors remain valid until the last legitimate free and remote return.

### 3.4 Geometry and lifecycle

- Pointer-to-descriptor mapping is deterministic arithmetic within a heap
  window.
- Every non-head page identifies its allocation/slab anchor.
- Decommitting payload never removes external management information.
- Logical free, retained, committed, and resident memory are distinct states
  and statistics.
- A logically selectable `UNUSED` payload page is inaccessible/fresh-zero;
  `RETAINED` is committed and immediately reusable. Uncertain payload VM work
  remains logically reserved and is marked `QUARANTINED` when its descriptor
  page is accessible.

Release builds may treat invalid pointers and double frees as language-level
undefined behavior. Debug/hardened builds check bounds, alignment, kind, class,
owner, generation, and bitmaps on cold/error paths.

### 3.5 Complete owner state versus advisory shared state

An exclusively owned policy structure must normally be complete, not a hint
that depends on a second reconstruction algorithm. The owner observes every
legal mutation, so it updates the authoritative structure at the transition,
removes cold entries directly, and quarantines corrupt metadata. Normal refill
must not fall back to scanning all owner metadata merely to recover information
that the same owner discarded earlier.

Advisory summaries are reserved for genuinely shared lock-free structures where
a publisher may pause between changing an authoritative leaf and updating its
summary. A consumer may repair such a summary only after validating the leaf,
with bounded work and an explicit memory-order argument. The chunk-claim
directory and abandoned-domain signal fit this exception; the owner-local slab
reuse queue does not.

The current mechanisms classify as follows:

| Structure | Writers | Authoritative state | Required treatment |
|---|---|---|---|
| Small-slab reuse queue | one live owner | complete circular compact-ID queue plus `remote_poll_page` | queue every slab except `slab[class]`, preserve discovery across density reorder, unlink directly |
| Exact slab arena scan | quiescent diagnostic caller | derived external-metadata view | separate archive oracle; absent from `libnalloc.so` |
| Validating slab allocation adapters | test/untrusted caller | validated slab state | separate archive object; trusted allocator refill does not link it |
| Owner page arena | one live owner | chunk list and page bitmaps | mutate directly; never reconstruct for allocation policy |
| Slab remote-free record | many remote threads, one drainer | atomic return bitmap | release OR plus acquire exchange; no summary or repair |
| Chunk/large-slot availability | many claimers and releasers | atomic leaf bitmaps | retain advisory-summary repair after leaf validation |
| Medium remote returns | many remote threads, one owner | isolated atomic returned-start bitmap | one release OR; owner acquire-exchanges only at transition |
| Abandoned-owner selection | many abandoners/adopters | registry state and immutable manifest | retain advisory selection repair/direct fallback |

Atomic claim-summary repair remains a real and necessary operation because a
shared publisher can stop between leaf and summary updates. Medium remote
return needs no summary repair: the bitmap word itself is authoritative.

Owner adoption, teardown, statistics, and corruption diagnosis may still scan
bounded external metadata to establish a new quiescent view. Those scans are
not allocation policy, never touch payload, and must not create a second mutable
truth alongside a live owner's complete state.

### 3.6 Prepare, consume, transition

Every repeated production mechanism follows one lifecycle pattern:

```text
prepare
  validate and normalize at the trust boundary
  complete fallible VM/metadata work
  construct complete stable execution state
  publish last

consume
  trust the published epoch
  use bounded arithmetic and direct state mutation
  stop only on an explicit capacity/lifecycle signal

transition
  leave the hot path
  drain, refill, reacquire, transfer, retire, or quarantine
  prepare and publish the next epoch
```

Production names describe the state being consumed, not whether a function is
"checked" or "prepared." An unsuffixed internal operation consumes an
established contract. A `try_*` operation validates fallible or untrusted input
and leaves its output or owned mutation unchanged when it rejects the request.
`is_canonical` and `validate_*` are diagnostic or lifecycle predicates, while
`*_transition` establishes the next epoch. `prepare` remains a lifecycle
verb, not a persistent type or state-name prefix.

At the allocator layer, a slab contains slots. A small allocation consumes one
object-stride slot; medium and large allocations consume contiguous page-stride
slots. The compact `nalloc_slab_cursor` stores the next absolute page-slot ID
and available slot count, preserving the two-word hot representation. Below the
slab layer, page arenas and page bitmaps allocate page ranges; low-level bit
primitives may still use the mathematical term "run" for consecutive bits.

Preparation may produce a compact ID, immutable base, bitmap mask, reciprocal,
generation, or direct external-metadata pointer. It does not imply a pointer-
heavy cache: compact IDs and fixed-base reconstruction remain the default, and
a richer allocation lane is accepted only when optimized cycles and dependency
depth justify its TLS, metadata, and `.text` cost. Prepared allocator state
always remains out of payload pages.

The consume phase does not repeatedly prove that its geometry, owner state,
policy, bitmap shape, or metadata publication is canonical. Those are epoch
preconditions. Size-to-class mapping and pointer-to-page/class routing are
intrinsic classification of a new request, not permission to repeat structural
validation. Release `free` assumes the C contract supplies null or an exact live
allocation; debug/hardened boundaries may validate that contract out of line.

An epoch ends at a precise signal such as an empty local bitmap, full range,
generation mismatch, unavailable atomic claim, ownership transition, detached
remote-return batch, or reclamation threshold. The consumer never scans or
repairs broad state merely because its capacity ended. The transition
owner establishes the next complete state and publishes it only after all
fallible prerequisites succeed.

Shared state cannot use an owner-only direct epoch across concurrent
mutation. Its established unit is instead an acquired/versioned snapshot or a
successfully claimed atomic state. Advisory-summary repair remains confined to
the shared exceptions in section 3.5. Public API normalization, process/thread
bootstrap, diagnostics, corruption handling, and quiescent teardown are also
deliberate preparation or transition boundaries rather than hot consumers.

Applied to the allocator regimes:

| Mechanism | Consumed state | Consume operation | Epoch-ending signal |
|---|---|---|---|
| Geometry/shadow mapping | immutable validated layout and fixed bases | direct ID/address arithmetic | runtime release or profile replacement |
| Small allocation | lazily bound TLS `small_cursor[class]`: payload base/stride and direct owner-local bitmap pointer | consume one cached/contiguous slot and construct the address | null bitmap pointer or no consumable slots |
| Same-owner small return | recent-slab lane, then the descriptor-selected class cursor | slot arithmetic and cached push, or one backing-bitmap set when full | cursor range miss or slab transition |
| General/remote small return | published dense descriptor and remote record | arithmetic route or one release OR | owner drain/ownership lifecycle |
| Shared page container | eight owner-local chunk page bitmaps | bounded exact range reservation/return | no suitable range or complete container retirement |
| Variable page-slot allocation | next page-slot ID, available slots, container ID, and reuse head/tail IDs | capacity/alignment check, cursor advance, one slot-range descriptor store, address arithmetic | requested slots do not fit the bound container |
| Same-owner variable return | external start descriptor plus cursor frontier | exact-frontier rewind and descriptor retirement | page differs from the frontier or older returns are pending |
| Remote drain | acquire-detached bitmap/list snapshot | owner-only merge/reconcile | detached batch consumed |
| Reclamation | quiescent exact retained selection | one bounded VM transaction | transaction completion or failure |

The allocator small-allocation entry applies this rule directly. Zero-filled TLS
contains 40 null class cursors. Therefore an unregistered thread executes the
same class lookup and failed cursor consume as an exhausted registered thread;
registration is owned by the out-of-line transition. A class is bound lazily
on first use and then names its payload base/stride and external owner-local
bitmap directly. Empty consumable state calls one bitmap transition, and that
transition owns the sole backing-availability test. A false result is the exact
signal to drain remote returns or enter reuse/refill policy; the caller does not
preview and recheck the same summary byte. Requests above 32 KiB branch directly
to the variable cursor and do not probe a TLS sentinel entry. `free` retains the
bound recent-slab route. A registered lane miss derives the page and reuses its
single descriptor load for class-cursor or variable-frontier return; only an
unregistered/foreign boundary enters the defensive process transition.

Small and variable-page allocation share the slab mechanism contract: prepare a
bounded collection of addressable payload units, consume until one exact
capacity signal fails, and transition out of line. Small uses fixed object
slots, a 21-byte ID cache, and a two-byte contiguous sequence. Every request
above the small ceiling uses one
24-byte owner-local variable-page-slot record regardless of whether policy
classifies it as medium or large. The common transition claims a generated extent-class
extent, prepares one returned-start segment per governed 2-MiB geometry chunk,
and publishes an exact slot-range descriptor for each allocation. Medium policy
uses a 2 MiB next-container target after the generated 1 MiB request cutover;
large policy uses a 16 MiB target. The cutover classifies a request, while the
target prepares backing for repeated requests and is independently tunable. An
already bound container may serve either route. VM commitment does not touch
payload pages, and generated extent classes remain a cold backing-source policy rather
than fixed allocation slots.

Both forms use external metadata and deterministic address arithmetic.
Variable-slot segment heads are immutable, and their local/remote maps occupy
separate cache lines. Remote free is one release OR. An acquire exchange
places a racing return in the current or next drain. The owner reconstructs
the returned slot count from its immutable slot-range descriptor without
touching payload. Exhaustion returns complete ranges to the exact owner-local
container page bitmaps and reserves the next bounded cursor from that same
authority. Allocation then consumes that cursor without consulting return
state again. There is no range-cache overflow or omitted-hole repair. The
mechanism, specializations, lifecycle, and byte budgets are specified in
[implementation/slab.md](implementation/slab.md); the completed
variable-page integration is in
[implementation/medium-slots.md](implementation/medium-slots.md).

### 3.7 Shared page containers

Production small slabs and variable allocations no longer require permanently
separate payload domains. They reserve child ranges from the same generated
16-MiB backing containers.

The first shared backing container is the existing 16-MiB generated container
on a 4-KiB-page profile. Its eight existing 2-MiB chunk page records become one
owner-local page provider. Exact page ranges may back fixed-slot slabs or
variable allocations. The container itself has no allocation-form state;
external `SLAB` and `SLOT_RANGE` descriptors remain authoritative for free.
Returning an empty child range makes those pages available to either form, so
cross-form reuse needs no conversion transaction.

Each 2-MiB chunk's existing external 128-byte page bitmap supplies exact page
availability. Segment-local and isolated atomic lines retain their current
variable-allocation start-return semantics, so same-owner and remote free do
not grow. Owner drain expands a returned start through its external descriptor
and returns the complete range to the chunk bitmaps. This removes the bounded
six-range cache, its omitted-hole repair behavior, and its live counter.
Complete container emptiness is derived from the page maps after remote drain.

Generated claims larger than 16 MiB remain dedicated to one variable
allocation in this package. Only its exact prefix is committed; the unused
virtual suffix is not offered to another child. This preserves support through
the current 1-GiB ceiling without retaining a second arbitrary-range mechanism.

The implementation extracts the range reservation/return boundary and
connects small refill to it. It reuses existing
container heads, segment bitmaps, owner chain, remote-return records, generated
extent class claims, and VM transactions. It adds no backing tree, split/coalesce
protocol, owner-root manifest, metadata plane, or extent representation.

No small or variable fast path enters the page provider. Those paths keep
consuming the bound slab or page cursor until exhaustion. The production DSO
is smaller than the documentation checkpoint and retains the same TLS and BSS
sizes. Requests above 1 GiB stay unsupported. The complete
ownership, byte budget, publication protocol, exclusions, and stop gates are in
[implementation/shared-page-containers.md](implementation/shared-page-containers.md).

## 4. Virtual-address geometry

### 4.1 Baseline

Let `P = 1 << page_shift` be the runtime OS page size. A geometry chunk contains
512 OS pages:

```text
chunk_pages       = 512
chunk_shift       = page_shift + 9
chunk_bytes       = 512 * P
descriptor_bytes  = 8
```

For 4 KiB pages, a chunk is 2 MiB and its descriptors occupy one 4 KiB page:

```text
payload chunk:       512 * 4096 = 2 MiB
dense descriptor:    512 * 8    = 4 KiB
base overhead:       1 / 512    = 0.1953125%
```

The primary 64-bit profile has a nominal limit of `2^32` payload pages. The
all-ones page ID is reserved as an invalid sentinel, so the concrete G16/4-KiB
geometry exposes `2^32 - 1` pages: 16 TiB minus 4 KiB, with a 32-GiB-minus-8-byte
logical descriptor range. Bootstrap page-rounds that descriptor extent and
reserves thirteen separate inaccessible VM regions: payload, dense descriptor,
owner-local control, shared remote-return control, run control, cold chunk
control, chunk lifecycle, owned-chunk manifest, owner registry, primary
metadata commit state, run commit state, slab commit state, and metadata commit
root. Only the bounded root is committed and initialized eagerly.

Bases are selected at initialization and remain fixed, not hard-coded absolute
addresses. Payload and metadata are separate mappings with guard regions around
metadata categories.

```c
x        = (uintptr_t)p - user_base;
page_id  = (uint32_t)(x >> page_shift);
chunk_id = page_id >> 9;
in_chunk = page_id & 511u;
desc     = meta_base + ((size_t)page_id * 8u);
```

The valid-pointer path needs a base subtraction, shifts/masks, and scaled add.
Debug/foreign-pointer handling first bounds-checks the payload window.

### 4.2 Evaluation of 512 pages

A 512-page chunk always needs a 4-KiB block of descriptors. That block is one
native metadata page only when the native page is 4 KiB. With 16-KiB pages, one
native metadata page holds four chunk descriptor blocks; with 64-KiB pages, it
holds sixteen. The descriptor cost is always eight bytes per native payload
page, so its byte overhead falls as native pages grow:

| Native page | Chunk bytes | Descriptor bytes/chunk | Descriptor overhead |
|---:|---:|---:|---:|
| 4 KiB | 2 MiB | 4 KiB | 0.1953125% |
| 16 KiB | 8 MiB | 4 KiB | 0.0488281% |
| 64 KiB | 32 MiB | 4 KiB | 0.0122070% |

Benefits:

- native-page descriptor commit/decommit in groups of one, four, or sixteen
  chunks for 4-, 16-, or 64-KiB pages;
- common 2 MiB huge-page alignment on 4 KiB systems;
- eight 64-bit page bitmap words plus a summary;
- a 9-bit chunk-local slab anchor;
- dense allocation amortizes committed descriptor pages across nearby chunks.

Costs:

- one active page commits a native descriptor page, which covers one chunk on
  4-KiB systems and may cover several neighboring chunks on larger-page systems;
- a contiguous 16 TiB reservation may conflict with address layouts;
- 64 KiB-page systems get 32 MiB policy units;
- sanitizers and other shadow-memory users may collide.

The page allocator therefore fills active chunks before opening new ones.

### 4.3 Profiles and fallbacks

Initial profiles target `G16` (16 TiB), `G4` (4 TiB), and `G1` (1 TiB).
All retain 32-bit IDs and descriptor arithmetic; bounds/top-level bitmap sizes
differ. Initialization tries the largest policy-selected compatible profile.
With larger pages, the valid page-ID count falls to preserve the profile's byte
target while the ID type and 512-page chunk geometry remain unchanged.

The implemented transaction tries the selected profile and then smaller
profiles only after reverse-order rollback. It publishes geometry only after
all thirteen reservations and commit-root initialization succeed. Every region
has a trailing native-page guard.
Metadata has a one-page leading guard; payload uses a one-chunk leading guard
to preserve chunk alignment. A failed release leaves an explicit cleanup handle
and prevents fallback. See
[implementation/geometry-bootstrap.md](implementation/geometry-bootstrap.md).

A later segmented profile may use a small fixed number of equal aligned windows
and one predictable range-selection branch, but no hash/tree on the small path.
A 32-bit port uses small segmented arenas and is not the initial performance
target. Initial performance platforms are 64-bit Linux and Windows; macOS and
AArch64 are later ports. Source must not assume x86 or 4 KiB pages.

### 4.4 Eight-byte descriptor

Every payload page has an eight-byte descriptor. It is initialized before a
pointer is published and not modified while legitimate frees may refer to the
allocation. Ordinary non-atomic loads are therefore valid; slow lifecycle code
owns writes.

The low four bits are the kind tag so dispatch requires one mask. The generated
numeric layouts are:

```text
SLAB
  [ 3: 0] kind              4 bits
  [ 9: 4] class_id          6 bits (up to 64 classes)
  [18:10] anchor_in_chunk   9 bits
  [50:19] owner_token      32 bits
  [57:51] shape_id          7 bits (up to 128 shapes)
  [63:58] immutable flags   6 bits

SLOT_RANGE
  [ 3: 0] kind              4 bits
  [23: 4] slot_count - 1   20 bits (1..262144)
  [55:24] request - 1      32 bits (1..2^32 bytes)
  [57:56] immutable flags   2 bits
  [63:58] zero/reserved     6 bits

EXTENT
  [ 3: 0] kind              4 bits
  [35: 4] anchor_page_id   32 bits
  [55:36] zero/reserved    20 bits
  [63:56] immutable flags   8 bits
```

Exact shifts and masks are generated by CMake and statically tested without C
bitfields. Slabs never cross chunk boundaries; a strong 16-bit chunk-page ID
holds the nine-bit anchor and reconstructs the full page ID by mask/or with the
referencing page. A medium or large slot allocation records its exact length and
original request size at its first slot only; continuation pages remain
`RETAINED` while reserved by the backing container. Medium policy bounds runs
to 512 pages; the shared encoding and large policy admit 262,144. The legacy
`EXTENT` encoding remains a low-level canonical format but is not selected by
production allocation. Current production kind values are `UNUSED=0`,
`SLAB=1`, `INTERNAL_GUARD=4`, `RETAINED=5`, `QUARANTINED=6`, and
`SLOT_RANGE=8`; kind 2 is retired and noncanonical. Zero therefore
represents an untouched descriptor page. Live flags record `COMMITTED` and
optionally `ZEROED`. Descriptors route and classify; they never hold occupancy
counters.

`try_*` constructors reject out-of-domain values without modifying their
output. Inline field extraction assumes the caller has already dispatched on
kind. Structural canonicality validates kind, sentinels, slot-range bounds,
zero extent-span page count, reserved bits, and canonical zero/guard encodings; heap bounds
and kind-specific lifecycle meaning remain policy checks.

### 4.5 Additional shadows

The dense descriptor is not forced to contain all state. Sparse, separately
reserved shadows use anchor page ID arithmetic for:

- owner-local slab control;
- shared remote-return control;
- slab and extent-head records;
- optional debug state;
- cold chunk/reclamation records.

The per-node available-chunk claim plane is compact indexed metadata rather
than a pointer-derived shadow. Its authoritative cost is one bit per chunk: one
MiB across the complete G16 window. It is reserved/committed in bounded claim
groups with a small always-accessible commit-state level, so a small process
does not fault the full plane merely to initialize a node. Optional hierarchy
bytes and native-page rounding are measured separately. The implemented
eight-byte commit-unit lifecycle is recorded in
[implementation/metadata-commit.md](implementation/metadata-commit.md). The
implemented primary and deep state-plane geometry and VM transaction are
recorded in [implementation/metadata-plane.md](implementation/metadata-plane.md).
The `RUN` geometry-region name is retained for layout compatibility, but its
current ordinary-prefix consumer is the slab head plane; the older
per-allocation run plane is historical.

The chunk lifecycle plane is a separate arithmetic shadow with one atomic
eight-byte owner-generation word per chunk. It reserves 64 MiB across G16. A
4-KiB lifecycle page covers 512 chunks, or 1 GiB of 4-KiB-page payload. Keeping
this explicitly shared state outside the owner-local page bitmap prevents
lifecycle inspection from invalidating its summary line. The word and its
tradeoffs are recorded in
[implementation/chunk-lifecycle.md](implementation/chunk-lifecycle.md).

Only pages corresponding to active, densely packed chunks will be committed.
The bootstrap reserves thirteen payload/metadata categories as independent
mappings with guards, allowing category-specific read-only protection and
optional protection keys. The commit root is always accessible; its record
commits and initializes one commit-state page, whose records then govern native
pages in the lifecycle, chunk-record, and dense-descriptor planes. Fixed plane biases preserve
arithmetic lookup without changing owner-local record geometry. Slab and
extent-head pages add one deeper lazy level: appended records in the ordinary
commit-state plane govern a separate head commit-state plane, whose records
govern native allocation-head pages. The chunk-aligned ordinary/extent partition
guarantees a native metadata page is initialized entirely as 32-byte slab
heads or entirely as 32-byte extent heads, preserving C object type without
another region. The much larger local and remote slab shadows use the same
three-level mechanism through a separate slab commit-state plane.
The 64-byte owned-chunk manifests occupy a 256-KiB guarded slot-indexed plane
governed by the same primary hierarchy.
The 64-byte explicitly shared owner-registry records occupy a separate 256-KiB
guarded slot-indexed plane governed by that hierarchy. Keeping registry writes
off immutable manifest and owner-local pages preserves their different
ownership and future protection policies.

For the G16/4-KiB profile, each direct 64-byte slab-record shadow reserves
almost 256 GiB, so owner-local plus remote shadows reserve almost 512 GiB. The
32-byte slab/extent-head shadow reserves another 128 GiB, and the
implemented 128-byte chunk page record reserves 1 GiB. Including the 32 GiB
dense descriptor window, the
baseline virtual metadata budget is about 674 GiB beside a 16 TiB payload
window. The lifecycle, manifest, registry, primary commit-state, run commit-
state, slab commit-state, and commit-root reservations add
64 MiB, 256 KiB, 256 KiB, 70,276 KiB, 256 MiB, 1 GiB, and 140 KiB.
Descriptor pages account for 64 MiB of primary state records; run-state pages
add 512 KiB, and manifest plus registry target pages add 1,024 bytes of records
to that plane. Slab-state pages add another 2 MiB of records to the primary
state plane.
These are sparse reservations; only the 140-KiB root is eagerly
committed at G16/4 KiB. Bootstrap validation confirms one root commit and falls
back to smaller profiles on mapping or root-
initialization failure; workload-level resident behavior remains to be measured
as shadows are populated. Smaller profiles scale proportionally.

## 5. Metadata categories and protection

### 5.1 Immutable/read-mostly

Geometry after initialization, class/shape tables, reciprocal multipliers,
dense descriptors during their lifetime, and CPU dispatch. Truly immutable
tables become read-only.

### 5.2 Thread-owned mutable

TLS slab references, owner/node token, local bitmap/summary, owner density
lists, and a bounded local empty-page cache. These lines have one writer;
unrelated threads' hot state is not packed together.

### 5.3 Explicitly shared/atomic

Remote bitmaps, abandoned notification/state, node-pool publication, and cold
pressure/epoch signals. Shared records are isolated from owner-local lines.
Padding follows ownership boundaries, not every structure.

### 5.4 Cold global/page management

Chunk summaries, run records, memory accounting, decay/pressure history, NUMA
claim maps, thread registry, and abandoned slabs. Production mutable state uses
single ownership or explicit lock-free publication even though it is cold. An
exact diagnostic snapshot may require quiescence; it does not justify adding a
lock to allocation or reclamation.

### 5.5 Guarding and MPK/PKU

Portable protection is structural: disjoint mappings, inaccessible guard
regions, debug bounds checks, read-only immutable tables, and metadata addresses
never offered as payload. Normal malloc/free never toggles `mprotect()`.

Linux/x86 protection keys are a later hardened mode. Pkeys tag mappings once;
thread-local PKRU changes permissions without page-table edits. Keys are scarce,
context-sensitive, have signal caveats, and `WRPKRU` is unprivileged. Thus:

- MPK is defense-in-depth against accidental writes, not arbitrary code;
- one key per metadata category may work; one per thread does not;
- two permission changes per allocation are benchmarked and not default;
- a lower-cost mode may protect only cold metadata, opening it on slow paths;
- normal hot local/remote bitmaps remain writable;
- signals/new threads must establish intended rights.

Primary references: Linux kernel
[Memory Protection Keys](https://docs.kernel.org/core-api/protection-keys.html)
and [pkeys(7)](https://man7.org/linux/man-pages/man7/pkeys.7.html).

## 6. Compact identity types

```c
typedef struct { uint32_t value; } nalloc_page_id;
typedef struct { uint32_t value; } nalloc_chunk_id;
typedef struct { uint32_t value; } nalloc_owner_token;
typedef struct { uint16_t value; } nalloc_slot_id;
typedef struct { uint16_t value; } nalloc_chunk_page_id;
typedef struct { uint8_t value; } nalloc_class_id;
```

Conversions are centralized, inline, and debug-checked. Invalid sentinels are
explicit and IDs are never silently interchangeable. A 32-bit page ID can
represent a nominal 16-TiB 4-KiB-page heap; reserving all ones as invalid makes
the largest concrete window one page smaller. Larger native pages increase the
type's theoretical coverage, while the initial profiles deliberately preserve
fixed byte targets. Chunk-local page indices need 9 bits. Slabs initially cap
at 256 slots.

Address representations and byte offsets use `uintptr_t`, not `intptr_t`.
Signed integer overflow is undefined and therefore does not make address
arithmetic safer. Supported targets must provide `uintptr_t` with enough bits
to round-trip a data pointer. Pointer-window bounds are checked before unsigned
base subtraction on checked paths; page IDs are widened to `uintptr_t` before
shifts/multiplication. Sizes use `size_t` with centralized checked add,
multiply, and alignment helpers. Code never subtracts unrelated C pointers.

Owner tokens are monotonically issued and never reused while a slab can refer
to them. Wrap enters a safe slow/failure mode; it never aliases a live token.

## 7. Size classes and slab shapes

### 7.1 Generated baseline table

The baseline candidate has 40 classes, 16-byte minimum alignment, and four
classes per doubling above 128:

```text
16, 32, 48, 64, 80, 96, 112, 128,
160, 192, 224, 256,
320, 384, 448, 512,
640, 768, 896, 1024,
1280, 1536, 1792, 2048,
2560, 3072, 3584, 4096,
5120, 6144, 7168, 8192,
10240, 12288, 14336, 16384,
20480, 24576, 28672, 32768
```

This is not a frozen ABI. Its worst discontinuity approaches 25% rounding,
which requires workload evidence. The initial
[size-class experiment](experiments/size-classes.md) found that its C44
construction barely improves aggregate synthetic waste, while C48 reduces it
by about 1.4 percentage points at the cost of eight more per-thread active IDs
and larger average slabs. C40 is now the generated implementation baseline and
C48 remains the active challenger. They compete on:

```text
requested-to-class waste + slab tail waste + resident control bytes
+ mapper latency/code + generated C++ text + alignment inflation
```

The generated table has one 16-byte record per class: final-word mask, Q32
reciprocal, size in 16-byte units, encoded slot count, and slab pages. Common
16-byte alignment, bitmap word count, and baseline shape ID are derived instead
of repeated, so the complete table occupies 640 bytes. C++ specialization tier
is a later policy and is not stored in allocator mechanism data. Generation is
offline and deterministically verified by CMake. The implementation and
measurements are recorded in
[implementation/size-class.md](implementation/size-class.md).

### 7.2 Mapping

- Through 128: direct rounded 16-byte-quantum arithmetic.
- Through 256 and 512: direct 32-byte- and 64-byte-quantum arithmetic.
- From 513 through 32,768: one generated byte lookup indexed at 128-byte
  granularity. All retained boundaries are aligned to that granularity, so no
  correction branch is required.
- The compact map occupies 256 immutable bytes. An alternating production A/B
  won all nine samples, reduced mixed-small median time by 4.3%, and reduced
  GCC/AArch64 `.text` by 32 bytes while increasing mapped read-only bytes by
  232 after section alignment.
- Constant C++ sizes: constexpr selection disappears at compile time.
- No long branch chain or per-request-byte table.

The generated allocation-policy layer additionally accepts alignment. For the
4-KiB-page C40 profile, it rounds the requested size to
`max(alignment, 16)` and then uses the same mapper. Exhaustive tests prove that
every power-of-two alignment through one page selects a class whose stride is
divisible by that alignment. The slab anchor is page-aligned, so no
per-allocation offset or header is needed. The compact result is a class ID for
small and exact page counts for both medium and large. Details and measurements
are in
[implementation/allocation-policy.md](implementation/allocation-policy.md).

Alternatives are judged on latency, branches, table/text bytes, and x86-64 plus
AArch64 assembly.

### 7.3 Shape

A slab is a payload-page range containing only user objects. It never crosses a
512-page chunk, has at most 256 slots, is page-aligned, and jointly limits tail
waste and stranded pages. Offline search chooses
`slab_pages`/`slot_count` per class. Its current score includes slab tail,
projected 128-byte control state, and dense descriptors. Its independent page-
count penalty is zero after focused upper-small refill measurements. Classes
below 32 KiB retain the 32-page/128-KiB candidate ceiling. The exact 32-KiB
class uses a measured 128-page/512-KiB exception with 16 slots, reducing a
512-object batch from 128 slab transitions to 32. The hard 256-slot and one-
chunk ceilings remain, and every selected C40 shape has zero slab tail. Whether objects may
cross pages remains a future search input because it trades tail waste against
fault/TLB behavior.

Normal malloc alignment is at least `alignof(max_align_t)`. Over-alignment up to
a page uses the alignment-rounded compatible C40 class while the request stays
within 32 KiB. Larger alignment routes to the page-slot mechanism,
whose active cursor hits when already aligned and otherwise transitions to an
aligned suffix while retaining skipped whole pages externally; neither an
arbitrary slab anchor nor native-page alignment alone guarantees it.
External descriptors/run records retain free information, never a prefix.

### 7.4 Slot arithmetic

The initial [reciprocal experiment](experiments/reciprocals.md) selects a
32-bit Q32 ceiling multiplier per small class. For classes below 32 KiB, valid
slab offsets remain below 128 KiB and the original error bound proves
`high32(offset * multiplier)` exact without correction. The enlarged 32-KiB
class is a power of two, so its Q32 reciprocal has zero error through the
512-KiB slab. The multiplier costs four bytes/class because the divisor is the
existing class size.

Checked/debug deallocation first orders `uintptr_t` addresses, then subtracts,
checks the slab bound, verifies `slot * class_size == offset`, and checks the
slot count. Normal paths operate under the valid-pointer contract and use the
bounded quotient directly. Address arithmetic remains unsigned: `intptr_t`
would introduce signed-overflow undefined behavior rather than prevent it.

Fixed-size C++ paths expose the class as a constant and allow the compiler to
choose constant multiply/shift or power-of-two arithmetic. They do not
instantiate a separate reciprocal implementation per type.

## 8. Slab mechanism

### 8.1 Metadata layout

Each anchor has independently addressed records:

```text
owner-local record (owner-only line)
  local_free[4]          non-atomic backing availability bits
  nonempty_word_mask     backing-bitmap summary
  cached_count           immediately consumable slot-ID count
  cached_slots[21]       owner-only byte-sized slot-ID stack
  first_contiguous_slot  first slot in an owner-only sequence
  contiguous_slot_count  remaining slots in that sequence
  slab[class]: remote_poll_page four-byte encoded remote-discovery page ID
  queued slab: reuse_next       four-byte encoded circular-queue next ID

remote record (isolated shared line)
  atomic remote_free[8]  returned, not drained; small uses words 0--3

owner small-slabs record (thread-owned, separate from slab records)
  slab[41]               biased 32-bit references for C40 plus one sentinel
  reuse_tail[40]         32-bit circular reuse-queue tails
  reserved               explicit zero alignment/canonical word
  policy word            C40 density-reorder mask; high bits zero
```

Unused words disappear from specialized operations, though baseline direct
records have a fixed maximum layout. Smaller local records may be tested;
remote records remain per-slab isolated to avoid unrelated writer contention.

Worst case is 128 bitmap bytes per slab plus dense descriptors. A one-page
16-byte slab has 256 slots and needs 64 actual local+remote bitmap bytes: two
state bits/slot cost 1.5625%, or 3.125% with both dedicated lines. Larger slabs
amortize line cost. Physical metadata overhead is benchmarked.

No `used` atomic/counter changes each operation. Slow paths calculate exact
occupancy from valid local bits and acquired remote snapshots.

The reusable local/remote bitmap portion is implemented and measured in
[implementation/bitmap.md](implementation/bitmap.md). Guarded slab-record
mapping, creation, owner-local allocation/free, and empty retirement are
implemented in [implementation/small-slab.md](implementation/small-slab.md). Lifecycle
remains later work. Density is deliberately not persisted in each slab record:
owner policy derives it from exact external bitmap occupancy. The 336-byte
`nalloc_small_slabs` record and its cold refill transaction are implemented in
[implementation/small-slabs.md](implementation/small-slabs.md). The
explicit-context integration of owner registration, automatic chunk refill,
generic local-free routing, and complete close is implemented in
[implementation/small-runtime.md](implementation/small-runtime.md).

### 8.2 Local allocation

The implemented pointer-free `nalloc_thread` state is exactly 448 bytes: a
336-byte `nalloc_small_slabs` record, one 24-byte shared variable-slot record,
an 80-byte owner domain, and eight bytes of bounded claim cursor/lifecycle
state. The Linux allocator entry layer adds 40 lazily bound 24-byte class cursors and
one 24-byte recent-slab return lane, for 1,432 bytes of initial-exec TLS. Their
direct pointers address only external owner-local metadata; they are prepared
execution data, never payload metadata, and are invalidated at lifecycle or
repurposing transitions. Geometry, node pool, VM backend, and density policy
live in a separate read-only context that outlives registered threads. There is
no object-pointer cache. A complete descriptor/bitmap scan was rejected as the
ordinary refill path after measuring 3.80 us for one described chunk and 31.4
us for eight with optimized GCC. Every slab transition instead queues the
exhausted prior slab in a complete owner-only circular compact-ID queue using
existing local-record padding. Density changes set one owner bit; refill
reorders only that queue, and cold retirement unlinks its target directly.
`remote_poll_page` discovers remote returns without an arena descriptor scan
and without coupling discovery order to density order. Its storage in
`slab[class]` external record is not part of the mechanism name.

The inline integrated attempt maps a small request to one of C40 classes,
selects that class's TLS cursor, and then pops one byte-sized slot ID or advances
one contiguous sequence. A null external-bitmap pointer is the zero-default
exhaustion signal, so first use and registered exhaustion share this attempt
without a lifecycle branch. Requests above the small ceiling enter the shared
variable cursor directly. The out-of-line
slot transition publishes four or more contiguous backing slots directly;
shorter first sequences use a bounded 21-ID fragmented fallback;
slab refill validates and reuses the queue head or publishes a new ID only after
transactional slab creation and the first allocation succeed. If the arena has
no logical capacity, one call makes at most one bounded claim-directory search
and one slab retry; it does not poll another allocator thread. Each owner holds
at most eight 2-MiB chunks. Sparse fallback is suppressed while the arena can
still grow so allocation prefers physically denser existing pages before
accepting sparse reuse at the hard owner-capacity boundary.
Before a replacement or queued slab is placed in `slab[class]`, the exhausted
prior slab is appended to the class reuse queue. Full slabs are therefore
indexed before a remote return arrives. Same-owner returns to queued slabs
set the class density-reorder bit; they do not add another link. Normal refill
inspects up to four queued slabs from `remote_poll_page`, or one complete
shorter cycle, and advances that ID after every visit. Density reorder preserves
the poll page. Discovery treats local availability and remote pending independently,
so sparse policy cannot hide a remote return behind or within an older sparse
slab. No queue entry is overwritten or rediscovered by an arena scan. The
slab-reference array remains first and common allocation does not
touch queue state.

```c
count = local->cached_count;
if (count != 0) {
    slot = local->cached_slots[--count];
    local->cached_count = count;
} else if (local->contiguous_slot_count != 0) {
    slot = local->first_contiguous_slot++;
    --local->contiguous_slot_count;
} else {
    transition;
}
return slab_base + slot * class_size;
```

Same-owner return pushes one slot ID while cached capacity remains. If the
21-byte stack is full, it sets only that returned slot in the backing bitmap;
it does not scan, flush, repair, or reprocess consumable state. Empty cached and
contiguous capacity calls an out-of-line transition whose single summary test
either publishes one bounded sequence/batch or reports total local exhaustion.
The latter
continues to the existing drain/select/acquire slab transition without a
caller-side preview of the same summary.

### 8.3 Local free

Descriptor supplies class, immutable owner, and chunk-local anchor. If owner
equals TLS, generated bounded reciprocal/constant arithmetic finds the slot and
sets the local bit. No atomic or payload access occurs. Debug validates the
slab bound, exact object start, slot count, and that the bit was clear.

The common return to `slab[class]` changes its owner-local bitmap and reads
`nalloc_small_slabs` to distinguish it from queued state. A queued
return additionally sets an ordinary owner-only reorder bit. Queue membership
was established by the slab transition. No atomic, payload, or shared/global
policy state is involved.

### 8.4 Remote free and drain

Different owner:

```c
old = atomic_fetch_or_explicit(&remote_free[word], bit,
                               memory_order_release);
```

Owner drain:

```c
remote = atomic_exchange_explicit(&remote_free[word], 0,
                                  memory_order_acquire);
assert((local_free[word] & remote) == 0);  /* debug */
local_free[word] |= remote;
```

Release/acquire orders reuse after remote free. Sequential consistency is not
needed. A pre-exchange OR is consumed; a post-exchange OR remains pending and
unavailable until the next drain. No return is lost.

The first Phase 4 integration is implemented in
[implementation/small-slab-remote.md](implementation/small-slab-remote.md).
The immutable descriptor routes a cross-owner pointer to one remote word; the
selected owner drains at local exhaustion, never on an ordinary allocation.
Final thread close drains every described slab in its existing bounded scan.
The normal routed same-owner path remains ordinary owner-local mutation and has
no measured regression beyond run variation.

A separate per-slab lifecycle/generation word is not needed for safe legal
remote return and empty retirement. Before the release OR, the slot remains
allocated in the local bitmap, so empty retirement fails. After the OR, the bit
is pending remotely or has been acquire-merged locally. Only all local bits plus
zero remote bits permit retirement. This does not make delayed duplicate free
valid; the validating path reports duplicates before drain and overlap at drain.

Remote returns to an older full slab are safe and final close consumes them.
Continued allocation discovers them through the exact owner-only circular queue
described in
[implementation/remote-polling.md](implementation/remote-polling.md). Normal
refill inspects up to four exact queued slabs from an independent advancing poll
ID, or one complete shorter cycle; hard owner capacity permits one complete
4,096-page-bounded queue pass. This adds no second remote atomic or metadata.
New exhausted slabs append without resetting discovery, so allocation growth
or density reorder cannot permanently hide an older returned slab.

Many writers to one word can contend. Four words distribute atomic modification
order but, when packed into the baseline remote line, do not distribute
cache-line ownership. The initial [bitmap experiment](experiments/bitmaps.md)
confirmed that packed one- and four-word layouts scale similarly under
adversarial single-slab contention. Giving each word a separate line scales
through four producers on the measured machine but expands remote state from 64
to 256 bytes. Packed remote state remains the baseline; sharding/combining are
later policies only if realistic workloads justify them.

### 8.5 Lifecycle

```text
OWNED -> ABANDONED -> EMPTY -> OWNED (new lifetime)
OWNED -------------> EMPTY -> OWNED (new lifetime)
```

Remote pending is bitmap state, not redundant lifecycle state. Full/dense/sparse
are owner-local policy categories.

At thread exit the owner stops allocation, publishes its exact arena manifest,
release-marks the stable domain abandoned, signals the node-local set, and
discards only its private view. Remote frees continue to permanent remote
records. One reaper restores exclusive maintenance permission under the
unchanged token, drains external records, and retires exact-empty slabs. If any
object remains live it republishes the reduced domain as abandoned; it never
puts those slabs into an allocation table. An 88-byte caller-owned reaper
handle retains a zero-chunk closing domain when a publisher is paused, so the
call returns instead of waiting and can resume later.

An abandoned live slab is not adopted for allocation. Empty reuse begins a new
lifetime after no legitimate old free can exist; descriptors/owner are
republished and state reset. Live adoption is a future experimental protocol,
not baseline complexity. Stable ownership also tends to place different
threads' objects on different cache lines, reducing application false sharing.
The integrated protocol and its remote-free/retirement ordering argument are in
[implementation/abandoned-slab.md](implementation/abandoned-slab.md).

The metadata-only property is also tested dynamically. With all eight payload
pages of a C39 slab inaccessible, remote return, owner drain/reuse,
abandonment, and empty reaping complete successfully. After eager discard, ten
optimized runs observe zero payload pages resident and zero page faults across
remote return and owner drain; an immediate payload-write control faults and
re-residents all eight pages. See
[implementation/cold-payload.md](implementation/cold-payload.md). The current
WSL2 AArch64 PMU has no HITM/cache-to-cache event, so that hardware counter is a
documented portability rerun rather than an inferred result.

## 9. Density and fragmentation policy

Mechanism exposes occupancy; the implemented owner policy classifies exact
snapshots with a caller-supplied `dense_min_live` threshold:

```text
full          no local availability after drain
dense partial above configurable occupancy threshold
sparse        below threshold; allocation disabled
empty         all valid bits local, remote empty
```

Refill density-orders the complete owner reuse queue and chooses the
fullest dense partial. It then reuses an empty slab or creates a slab. Sparse candidates
receive no new allocations so live objects can die naturally. An explicit
policy flag may select the fullest known sparse candidate only after creation
reports logical arena exhaustion:

```text
new allocations -> dense allocation slabs
sparse old slabs -> no new allocations -> eventually empty -> reclaim/cache
```

The initial policy has no hysteresis field; categories are derived rather than
stored. Active transitions publish full slabs into the queue and later
candidate returns publish only a reorder bit. Per-class thresholds
and future hysteresis may vary by lifetime and memory pressure without changing
the bitmap mechanism. Nonmoving policy cannot repair one immortal survivor;
metrics must expose that honestly.

A requested registered-owner safe point now closes the logical-free-to-
retained gap before measuring physical retention. It walks only that owner's
complete page-container chain, then drains the complete compact-ID slab
queues. Consecutive empty current/queue-head slabs retire linearly up to the
4,096-page owner ceiling; after a live current, at most one empty interior slab
retires per class so arbitrary unlink never becomes a repeated prefix scan.
REPORT observes the newly
retained ordinary pages; RECLAIM may decommit them immediately. Live owners do
not scan the shared extent pool. Only abandoned recovery, which no longer has
the owner-local chain head, resolves its immutable token across that pool. This
keeps one node generation proportional to the sum of owned containers and slab
pages rather than owners times shared extents. The exact bounds and race proof
are in
[implementation/owner-cache-retirement.md](implementation/owner-cache-retirement.md).

```text
object fragmentation = sum(usable bytes) / sum(requested live bytes)
page fragmentation   = committed payload pages / ceil(live usable bytes / P)
RSS fragmentation    = allocator-attributed RSS / live requested bytes
metadata density     = resident metadata bytes / live requested MiB
```

Reports separate payload RSS, metadata RSS, retained dirty, lazy reclaimable,
eagerly discarded, unbacked reserved, absolute values, and high-water marks.
The implemented counter-free snapshot foundation already derives live usable,
known requested, described, committed, retained, quarantined, unresolved, and
remote-pending state. Small requested bytes remain workload knowledge because
the allocator deliberately stores no per-object requested size. RSS/residency,
pressure, decay, and high-water telemetry remain Phase 6 policy and OS work.

## 10. Page/chunk allocation and NUMA

A chunk has a 128-byte, two-cache-line record: eight 64-bit free-page leaves in
the first line and the leaf/chunk summaries in the second. Single-page search
uses two `ctz` operations. Run search uses word operations and cached prefix,
suffix, and longest-free values. The implemented mechanism and measurements are
recorded in [implementation/page-bitmap.md](implementation/page-bitmap.md).
The implemented exact 256-chunk directory and locked transactional page-pool
shard remain useful measured reference mechanisms, as recorded in
[implementation/chunk-directory.md](implementation/chunk-directory.md) and
[implementation/page-pool.md](implementation/page-pool.md). They are not the
production synchronization design because a paused shard-lock holder prevents
progress and can hold the lock across a VM call.

### 10.1 Ownership hierarchy

Page allocation extends stable ownership from slabs to whole chunks:

```text
thread TLS -> owner-local page arena -> exclusively owned chunks
           -> current NUMA node -> atomic available-chunk claim plane
                                -> OS commit/first touch when necessary
```

An owned chunk supplies slabs for multiple size classes and medium runs; it is
not dedicated to one class. Its existing 128-byte page bitmap is ordinary
single-writer state. Cross-word run allocation therefore stays a compact local
transaction rather than becoming a multiword atomic protocol. A thread fills
partial owned chunks before claiming another and holds only a bounded number of
candidate chunks. Empty chunks can be retained locally within a policy bound or
returned to their node.

### 10.2 Atomic chunk claim plane

Each NUMA node exposes authoritative atomic leaf bits, one bit per chunk. A set
bit means that the chunk may be claimed. Claim uses CAS to clear one selected
bit; return uses release `fetch_or` after routing descriptors and owner state
have been retired. For G16, the authoritative leaves cost one MiB of virtual
storage for the entire 16-TiB payload window before optional summaries.

The implemented leaf-level mechanism groups 256 aligned chunk IDs in one
64-byte cache line: four atomic 64-bit leaves, a 32-bit advisory word summary,
and compact immutable geometry. It costs 0.25 bytes per governed chunk, or
2 MiB if every G16 group is materialized, including alignment and summaries.
Its protocol and measurements are recorded in
[implementation/chunk-claim.md](implementation/chunk-claim.md). The lifecycle
word is recorded separately in
[implementation/chunk-lifecycle.md](implementation/chunk-lifecycle.md).
The implemented top-level directory adds one advisory bit per claim group and
one advisory bit per 64 group words. It is 4,224 bytes for the G16 ceiling of
32,768 groups and stores no group pointers. A caller supplies the contiguous
group plane, a starting group, and a bounded attempt budget. Its protocol and
the owner-local arena are recorded in
[implementation/page-arena.md](implementation/page-arena.md). The guarded
production node pool now places that directory beside one contiguous claim
group plane, the abandoned set, and registry slot pool. It commits and
initializes this out-of-band region before preparing every assigned registry
page and publishing the node. NUMA range assignment and placement remain policy
above the mechanism. See
[implementation/node-pool.md](implementation/node-pool.md).

Hierarchical nonempty summaries accelerate selection but are hints, not
allocation truth. A stale-positive hint only causes a failed group attempt.
The directory clears a failed group hint, acquire-rechecks the authoritative
group leaves, and restores a racing return. It similarly repairs its parent
word hint. A complete bounded scan of the 512 group-hint words bypasses a stale
parent negative; a return paused between its authoritative group release and
directory publication may cause only a transient no-result return. Selection
starts at a caller-provided thread-hashed or round-robin group to avoid making
the lowest leaf a contention point. One call attempts at most eight
authoritative groups; policy retries or tries another node. A successful leaf
transition, followed by lifecycle publication, is the sole ownership
authority; there is no coherently mutable shared full/partial/empty tree.

The implemented lifecycle plane uses one dense lock-free 64-bit word per chunk:
three state bits, a non-wrapping 29-bit generation, and the complete 32-bit
owner token. The separate plane keeps shared lifecycle traffic off the
owner-local chunk page-bitmap record. Its states are:

```text
UNINITIALIZED -> INITIALIZING -> OWNED -> RETIRING -> AVAILABLE
                              \-> ABANDONED -> ADOPTING -> OWNED
uncertain transition or generation exhaustion -> QUARANTINED
```

Every transition is one bounded CAS against an exact owner-generation stamp.
No thread waits on `INITIALIZING`, `RETIRING`, or `ADOPTING`; it skips that
chunk. Only a registry entry explicitly published `ABANDONED` may be adopted,
and exactly one adopter can win. A slow live owner is never stolen from. Thread
teardown publishes its owned-chunk manifest after the owner becomes quiescent
and before making abandonment visible. Allocation-unit remote bitmaps remain
externally addressable under the stable token. Generation never wraps:
exhaustion quarantines the chunk.
The mechanism and measurements are recorded in
[implementation/chunk-lifecycle.md](implementation/chunk-lifecycle.md).

The implemented node-local abandoned-domain set uses one atomic bit per owner
registry slot. Its fixed 4,096-bit plane is 512 bytes/node for the 4,095-slot
registry ceiling. Registry `ABANDONED` state remains authoritative; the bitmap
is an idempotent level signal, so stale bits and owner-generation reuse need no
intrusive links or ABA tag. Selection first consumes signaled slots, then scans
the same caller-bounded registry groups directly. The second pass lets progress
continue when a publisher is paused before signaling or a candidate clearer is
paused before the adoption CAS. See
[implementation/abandoned-set.md](implementation/abandoned-set.md).

The implemented registry-slot pool adds 512 bytes of authoritative atomic
leaves and one 64-byte immutable geometry line per contiguous global slot
range. Acquisition uses at most one CAS per visited word and skips interference;
final close returns a slot with one release `fetch_or`. Range-aware abandoned
discovery indexes bits and records locally while tokens retain global slots,
allowing later NUMA nodes to receive disjoint ranges without widening the
32-bit token. See
[implementation/registry-slot-pool.md](implementation/registry-slot-pool.md).

The implemented production owner-domain transaction joins these node and
registry mechanisms without adding another TLS record. A successful
registration acquires a node-local slot, arithmetically resolves its prepared
global record, activates the next nonwrapping token generation, initializes an
80-byte private page arena, and only then publishes the output. Final close
requires that arena to own zero chunks, advances `ACTIVE -> CLOSING`, and
then publishes `AVAILABLE` before release-returning the slot bitmap bit. Remote
returns have already been reconciled through their allocation-unit bitmaps;
there is no registry queue or publisher lease to wait for. See
[implementation/owner-domain.md](implementation/owner-domain.md).

The set has no global summary word: a complete hint scan is bounded by 64 atomic
loads, while a summary would add shared publication traffic to this cold path.
One owner signal is a release bitmap OR. Exactly one adopter still wins the
registry's acquire-release `ABANDONED -> ADOPTING` transition. A paused adopter
after that CAS can strand its domain but cannot prevent adoption of another
domain.

The implemented owned-chunk manifest is one ordinary 64-byte cache line per
registry slot. Eight packed words preserve the arena's chunk IDs, exact
lifecycle generations, and descriptor-observed mask; zero tail entries encode
the count. The owner writes the immutable record before release-publishing
registry `ABANDONED`, and the sole acquire adopter restores a private arena.
See
[implementation/owned-chunk-manifest.md](implementation/owned-chunk-manifest.md).

The token denotes a stable domain rather than a particular executing thread.
The implemented cold recovery transaction therefore restores the arena under
the same token and leaves its exact chunk lifecycle stamps `OWNED`; the registry
CAS transfers permission to mutate the domain. This avoids rewriting live
descriptors and redirecting remote frees. Before dereferencing any recovered
metadata, an arithmetic root-first preflight proves the corresponding state and
target pages committed. Exact external validation precedes registry
reactivation; rejection restores `ABANDONED` and republishes the level signal.
See [implementation/owner-recovery.md](implementation/owner-recovery.md).

The per-chunk `ABANDONED`/`ADOPTING` transitions remain available for a future
explicit cross-domain transfer protocol, not the baseline thread-exit path.
Restored page bitmaps and isolated-chunk masks preserve allocation ownership.
After registry reactivation, the exclusive reaper drains small, medium, and
page-slot remote bitmaps before it can retire empty state or reabandon
live state.

### 10.3 Metadata commitment and failure

The atomic claim plane will be bootstrapped separately before it can select a
chunk. The lifecycle and owner-local chunk-record planes use the implemented
two-level hierarchy: an eagerly committed root record governs one commit-state
page, and each record in that initialized state page governs one native target
page. Native metadata pages shared by several chunk records use the eight-byte
owner-generation state word: `UNCOMMITTED`, `COMMITTING`, `COMMITTED`,
`ROLLING_BACK`, or `QUARANTINED`. One claimer performs the VM operation. Other
threads skip `COMMITTING` and `ROLLING_BACK`; they never poll an initializer or
rollback owner. An abandoned initializer is recoverable through its stable
registry record only when the backend's same-range commit and complete
reinitialization are documented and tested as idempotent. Otherwise the
uncertain unit remains quarantined until heap teardown; correctness takes
priority over recovering its capacity. The standalone mechanism, concrete
failure transaction, footprint, and contention ceiling are recorded in
[implementation/metadata-commit.md](implementation/metadata-commit.md) and its
geometry/VM integration in
[implementation/metadata-plane.md](implementation/metadata-plane.md).

Payload-to-lifecycle and target-to-state/root mapping is checked arithmetic at
the cold boundary and has no table, tree, hash, stored pointer, or payload
access. State-page publication uses release/acquire ordering, so no thread may
form or dereference a target commit record until the root transaction reports
`READY`. A contended root or target returns `SKIPPED`; selection tries other
capacity. The transaction performs at most one commit and, only after an
initializer failure, one rollback decommit. Failed/uncertain VM operations
quarantine precisely that unit. Commit state remains accessible until heap
teardown; governed metadata is not decommitted in the initial policy.

After claiming a chunk, the implemented arena transaction commits the dense
lifecycle page, advances the exact record to `INITIALIZING`, commits the chunk
record page, initializes only the claimed chunk's 128-byte page bitmap, and
release-publishes `OWNED`. Other records sharing the native chunk-record page
remain logically inaccessible until their own lifecycle transaction initializes
them. Retryable or skipped work aborts lifecycle state before restoring the
availability bit. Uncertain VM or corrupt publication leaves the exact claim
cleared and quarantines lifecycle state when accessible. Metadata normally
remains committed until heap teardown, avoiding a concurrent metadata-decommit
protocol and keeping arithmetic routing stable.

### 10.4 Slab-slot returns

Same-owner small, medium, and large returns modify only owner-local
external metadata. Remote frees in all three forms perform one release OR in
the target allocation unit's isolated remote bitmap cache line. The owner
drains only when active capacity is insufficient, during reconciliation, or
during close. Variable-unit drain uses a relaxed load only to skip an
advisory-empty word and acquire-exchanges a word observed nonzero. A missed
racing OR remains authoritative for the next drain and cannot authorize
retirement; `free` performs no payload access.

Small refill reserves at most 128 low-address pages from the same owner-local
16-MiB page container used by variable ranges. The range stays inside one
geometry chunk. Its transaction prepares the external bitmap and descriptor
span, publishes the slab only after all fallible work succeeds, and returns the
exact range on a known failure. An uncertain publication quarantines the range.
The production path never acquires an ordinary small chunk. This adds no thread
state and no instruction to repeated allocation or any free path.

The first sparse medium-origin container also prepares the 32 local/remote
bitmap-page pairs addressed by the 128-page upper-small shape. These 64
independently guarded metadata pages govern 16 MiB with a 256-KiB ceiling; 16
are already resident for page-container control, so the measured earlier
residency is 192 KiB. Preparation is best effort and each existing metadata
transaction remains independently failure-atomic. It touches no payload and
adds no instruction to a repeated allocation or free. If the container is
later repurposed, 32-KiB slab publication initializes only the selected records
and does not incur the former metadata page faults.

Medium and large are policy routes into one variable form of the slab contract.
One compact TLS record names the bound shared backing container and holds its
next page, remaining pages, and reuse head/tail.
Allocation aligns and advances that cursor, publishes one exact `SLOT_RANGE`
start descriptor, and reconstructs the payload address. The request consumes
only its page-rounded length; policy supplies the next-container target, and a
generated extent class determines the rounded cold backing capacity. The default
targets are 2 MiB for medium-route exhaustion and 16 MiB for large-route
exhaustion. A bound container crosses that policy boundary without a branch.
The first medium container receives best-effort avoid-huge advice after commit
but before payload first touch; later medium containers receive prefer-huge
advice. Large-route containers request prefer-huge advice immediately. These
are cold VM backing-policy inputs, not separate allocation mechanisms. The
zero/exhausted container reference identifies the first medium
container without another TLS field or fast-path check; unsupported advice does
not fail allocation or create a backing assumption.

A same-owner free of the most recently consumed allocation reuses the descriptor
already loaded by registered routing, compares its page ID with the
cursor frontier, rewinds the cursor, and retires only that external descriptor.
The zeroed/exhausted cursor has frontier page ID zero, which geometry never
returns as live payload, so a separate container-state check is unnecessary.
This prepares the exact address for the next allocation without a bitmap repair,
owner re-resolution, atomic, or transition. An older same-owner allocation sets
one ordinary returned-start bit, and a remote free performs one release OR.
Neither fallback is inspected while validated tail capacity can still satisfy
requests.

Exhaustion transfers out of line. The transition returns an unused cursor
suffix to the exact page maps, drains remote segments from reuse entries,
removes and inspects at most four owner-only queued containers from a FIFO reuse
queue, or claims and prepares another backing extent. Unbinding
and inspected misses append at the tail, so a wide allocation batch cannot
hide older empty containers behind the containers it just consumed.
Owner drain resolves returned starts through their external descriptors and
returns each exact range to the container's eight chunk page bitmaps. A bounded
64-word search reserves at least one 2-MiB cursor batch when possible, falling
back to the exact request under fragmentation. Variable ranges prefer high page
IDs; fixed slabs prefer low page IDs. These searches occur only at transition;
the allocation and free paths do not grow.

The reciprocal transition from variable ranges to small objects performs one
bounded owner-only pass before preparing a small slab. It inspects at most four
FIFO entries and drains at most 4,096 pages of external return metadata. It
preserves one reusable container, preferring one without successful huge-page
preference, and retires/decommits other proved-empty containers through the
normal exact extent transaction. Live or over-budget entries return to the
FIFO tail. This adds no free-path work, payload access, wait, or persistent
metadata; it is a portable allocation policy invoked only after a small consume
miss.
Every governed 2-MiB segment has a 32-byte
immutable owner/generation head plus isolated local and remote returned-start
records. Preparation commits only a missing retained prefix, marks the complete
container descriptor range retained, publishes all segment heads, and then
release-publishes one `OWNED(owner, control, extent class)` container marker before
the TLS range. Rollover acquire-reads this marker once per reuse entry; that
acquired ownership boundary proves the segment and descriptor metadata accessible, so
the bounded traversal derives their records arithmetically rather than
repeating commitment-tree resolution. It still checks immutable
owner/generation/shape and canonical returned descriptors before mutation. The
request through the 1-GiB ceiling remains valid; one container governs at most
262,144 pages.
Commitment does not touch user pages. Close or abandoned-owner reaping uses the
markers to discover containers, drain exact returned slot ranges, retire external
metadata, and release backing claims only after the exact page maps prove the
container empty. There is no ordinary-chunk medium engine or direct exact-extent fallback.
The lifecycle, memory ordering, target sweep, and fairness evidence are in
[implementation/medium-slots.md](implementation/medium-slots.md) and
[implementation/page-slot.md](implementation/page-slot.md).

#### Historical exact-page-range checkpoint (removed)

The material below through the large-allocation subsection records the former
per-allocation run-head/registry-queue design. Its source, tests, and benchmarks
were removed on 2026-08-26; it is retained only to preserve the rationale and
measured path that motivated the slab replacement.

Same-owner page returns update the owner-local bitmap directly. Remote slab
frees use the isolated atomic bitmap described in Section 8. Medium allocations
use their external run-head record as a compact-ID return node: one free claims
`LIVE -> RETURNING`, completes the external link, publishes `RETURNED`, and then
publishes the run ID to the immutable owner's external MPSC return head. The
owner or an abandoned-owner adopter drains that head before changing the local
page bitmap. No return metadata is stored in payload and no atomic transaction
spans page-bitmap words.

The standalone 32-byte run-head state mechanism is implemented. It stores one
atomic owner/generation/state word, an external next page ID, compact immutable
run shape/routing fields, and eight reserved bytes. Activation release-publishes
those fields; one free wins `LIVE -> RETURNING`, then release-publishes its link
as `RETURNED`. The implemented owner registry completes registry-head
publication with a cache-line-isolated 64-byte shared record, a stable
12-bit-slot/20-bit-generation owner token, a 20-bit active-publisher count, and
a versioned compact-ID MPSC head. See
[implementation/run-head.md](implementation/run-head.md) and
[implementation/owner-registry.md](implementation/owner-registry.md).

The implemented returned-run reclaimer acquire-consumes one detached chain
through an injected external-record resolver. It performs a complete bounded
validation pass before mutation, then claims each exact `RETURNED` stamp,
clears its page-range descriptor span, returns ordinary owner-local bitmap bits,
and publishes `AVAILABLE`. Production recovery supplies the implemented three-
level guarded arithmetic resolver; child metadata is never accessed before its
parent readiness publication. At most 2,048 two-page runs can fit in one eight-
chunk domain. A longer chain or cycle is corrupt rather than an unbounded
traversal. See [implementation/returned-run.md](implementation/returned-run.md)
and [implementation/run-plane.md](implementation/run-plane.md).

Remote run publication acquires a registry lease, wins and release-publishes
the external run record, release-CASes the page ID into the tagged head, then
releases its lease. The owner or sole adopter acquire-detaches a complete stack.
The lease pins only final token reuse: abandonment and adoption preserve its
count and continue without waiting. Final close rejects new leases and fails
immediately until existing publishers and the queue are empty. A stopped
publisher can strand only cleanup of its one closing domain, not unrelated
allocation or adoption. This is a lock-free medium slow path; the small remote
free remains one bitmap `fetch_or` with no registry lease.

Recovery detaches one acquire-observed chain while registry state is
`ADOPTING`. Returns published after that CAS remain on the new head for the
reactivated owner. Before detachment, recovery rejection can restore
`ABANDONED`; after detachment, malformed cleanup ownership terminally
quarantines only the exact domain. Existing publisher leases may release from
that state, but new leases reject it. The terminal record and any later
in-flight publication remain external and retained for diagnosis.

The 32-byte stride would let adjacent run records share a cache line. The
mechanism therefore requires medium runs to span at least two payload pages:
nonoverlapping live heads are then at least 64 metadata bytes apart. One-page
requests remain slab allocations, including with 64-KiB native pages. This
constraint avoids doubling the complete run shadow while structurally
preventing cross-owner live-head false sharing.

The initial owner-local arena is an 80-byte compact-ID mechanism with eight
`(chunk_id, generation)` entries. Local page/run allocation searches from a
caller-selected entry and mutates only the chosen ordinary page bitmap; return
derives the chunk ID arithmetically and searches the bounded eight entries.
Both operations use no atomic, lock, VM call, global mutation, or payload
access. Empty retirement removes the local entry before publishing lifecycle
`AVAILABLE` and finally release-returning the authoritative claim bit. The
eight-chunk bound is an initial replaceable policy ceiling, not a claim that
eight is optimal.

The implemented descriptor-span mechanism publishes one slab or page-range
descriptor across an already reserved owner-local run of at most 512 pages.
Descriptors are stable while a run head is `LIVE`; the sole owner may replace
the complete page-range shape only while that head is transient. Such a run
occupies at most one native descriptor page. The existing
metadata hierarchy makes that page accessible before ordinary descriptor
writes. A skipped/retryable preparation can return the unpublished logical
pages; an uncertain/quarantined preparation retains them. Retirement validates
and replaces the complete span with fresh or retained state before returning
page-bitmap bits. One byte in the unchanged
80-byte arena records which of its eight entries has observed a descriptor
page. Empty chunk retirement accepts only inactive `UNUSED` or `RETAINED`
descriptors; any live or `QUARANTINED` page keeps the exact chunk unavailable.

The first Phase 5 integration composes those mechanisms into an allocation-
free `nalloc_medium_runtime`. A caller supplies the existing stable owner
domain and selection hints; the read-only runtime adds no per-owner state.
Supported requests round to 2 through 512 native pages and stay inside one
chunk. Allocation reserves owner-local bitmap bits, prepares the external run
record and descriptor page, captures fresh/retained state, commits payload only
when at least one page is fresh, activates the run lifetime, and publishes the
external descriptor last. A mixed span uses one idempotent whole-range commit:
fresh pages become accessible/zero while already committed pages retain their
bytes, so the run is not advertised as wholly zeroed. Same-owner free validates
the exact base through descriptor and run-head metadata before retiring the
span to `RETAINED`. Cross-owner free publishes only the external run head and
registry stack; owner drain performs the same external retirement. Neither free
path reads or writes payload pages or calls the OS.

Same-owner medium `realloc` changes physical shape only when the target remains
in the medium regime and the page-rounded count changes. The versioned head
acquire-release claims `LIVE -> INITIALIZING`; while transient, the owner may
exact-claim an adjacent bitmap suffix, commit only fresh growth pages, or retire
a shrink suffix to `RETAINED`. Complete descriptor preflight precedes mutation,
then updated external fields are release-published with `INITIALIZING -> LIVE`.
Busy adjacency leaves the old allocation unchanged and invokes the normal
move fallback. Known-safe failures restore the old shape; uncertain suffix VM
state is quarantined externally. The transaction is bounded by 512 descriptors
and eight bitmap words, adds no metadata, and does not access existing payload.
A remote return never polls a transient head. Valid `realloc` and free calls on
the same object still require caller lifetime synchronization.

The same descriptor-state mechanism guards slab creation. This is required for
cross-regime safety: slabs and medium runs may reuse the same pages, so neither
may return uncertain payload-commit state as selectable `RETAINED` storage. A
failed/uncertain commit keeps the ordinary page bits reserved and replaces the
complete free descriptor span with `QUARANTINED`. Retained slab or medium reuse
skips `commit`; fresh and mixed spans call it. Logical free still does not
discard or decommit. Native-page alignment is the only supported medium
alignment at this checkpoint. Public thresholds, over-aligned routing, C
allocation semantics, and multi-chunk extents remain above this mechanism.

Owner drain first validates the private arena, then acquire-detaches the
registry stack. Any failure after detachment terminally changes the exact
registry domain from `ACTIVE` to `QUARANTINED`, preserving cleanup ownership
and rejecting new publication leases. The transition retries only when the
shared publisher count changes; every failed CAS is system progress, and it
does not wait for existing publishers to release. Their counts are preserved
in the quarantined word and may later release.

Abandoned-domain maintenance now composes slab and medium reconciliation under
the same stable token. After adoption and one returned-run drain, the sole
reaper scans at most eight 512-page descriptor chunks. It accepts exact medium
heads in `LIVE`, `RETURNING`, or `RETURNED`; all mean that the descriptor span
must remain reserved for this pass. A stable run-head field read is retried at
most three times, enough for the monotonic two-transition remote publication
sequence without waiting for a paused publisher. Any remaining slab or run
causes the reduced arena to be republished `ABANDONED`. When no live descriptor
remains, chunks and the registry slot close normally. Malformed external state
terminally quarantines the exact registry domain. The scan, return drain, and
republication never access payload or call the OS.

See [implementation/medium-runtime.md](implementation/medium-runtime.md) and
[implementation/abandoned-medium.md](implementation/abandoned-medium.md) for
the transaction, failure boundaries, benchmark scope, and remaining work.

### 10.5 Shared extent classes

Page containers use size-segregated fixed-geometry extent classes. Each
extent class is an array of equal-stride chunk-aligned extents, so one authoritative
atomic bit claims the whole multi-chunk virtual slot. The VM transaction later
commits only the native-page-rounded requested range; unused class capacity and
the stride tail remain uncommitted. The implemented candidate table contains
25 immutable eight-byte records from 256 KiB through 1 GiB, using alternating
1.5x and 2x usable-size progression. A stride is the usable page count rounded
to complete 2-MiB chunks; the gap is virtual and is never committed as allocator
metadata. The validating mapper selects the first adequate stride compatible with
the requested power-of-two alignment.

One 64-byte claim group represents up to 256 complete extents with four
authoritative atomic leaf words and one advisory summary. It stores compact
extent class, first-chunk, stride, and extent IDs but no pointers. Chunk acquisition and
extent acquisition share one direct atomic-slot mechanism after their
domain-specific validating boundaries. Claim uses acquire CAS; release uses a
release OR only after external descriptor/head retirement. A stale-negative
summary cannot hide an extent because claim falls back to all four leaves and
repairs the summary. The shared line is extent-acquisition state, not
owner-local malloc state; geometry policy must distribute independent groups
instead of directing threads to one contended line.

The final one-eighth of each 4-KiB geometry profile is an immutable extent
partition. Equal chunk budgets and stride alignment produce 25 ordered extent-class spans;
one compact route reconstructs extent class, group, group-local extent, and chunk
offset. Extent classes compose as many 256-extent groups as needed. The geometry layout
publishes the ordinary-prefix boundary and node pools cannot claim across it.
Its 4-KiB payload base is 1-GiB aligned, so a stride-compatible power-of-two
alignment remains valid after address reconstruction.

A dedicated guarded metadata reservation now materializes all generated groups.
Its immutable 128-byte extent class directory occupies a complete 4-KiB page, leaving
an independent future read-only/MPK protection boundary, and each mutable
atomic group occupies one isolated 64-byte shared line beginning on the next
page. G16/G4/G1 commit 100/32/12 KiB and contain 1,510/386/112 groups. Claim
selection circularly scans at most the selected extent class's 164/41/11 groups; hints
and cursor distribution remain replaceable policy. Bootstrap validates and
initializes before publishing `READY`, while failed OS cleanup preserves an
exact cleanup-only reservation handle. Normal claim/release performs no lock,
OS call, stored-pointer traversal, or payload access. See
[implementation/extent-pool.md](implementation/extent-pool.md).

One pointer-free 32-byte external head owns each selected backing-container
anchor's logical generation and retained committed-prefix facts. An exact
extent claimant acquire-claims `INITIALIZING`; after retained-prefix
preparation and all segment metadata publication it release-publishes `OWNED`
owner/control/extent class fields. Exclusive empty-container retirement acquire-release
claims `RETIRING`; losing transitions never read fields that a later generation
may rewrite. Exact rollback or retirement publishes `AVAILABLE`, while
uncertain VM work publishes `QUARANTINED` and keeps the extent claimed. There
is no lock, spin loop, stored pointer, or payload access in this state
mechanism. Its stride matches the existing page-indexed
allocation-head shadow, so it adds no virtual region. The implemented extent
adapter accepts only chunk-aligned anchors in the fixed extent tail, while the
medium adapter now rejects that tail. This prevents either API from
initializing a native head page as the other C record type. See
[implementation/extent-head.md](implementation/extent-head.md) and
[implementation/extent-metadata.md](implementation/extent-metadata.md).

The same atomic head word publishes state, generation, and a 19-bit
0--262,144 committed-prefix count. This uses formerly reserved bits and leaves
the 32-byte record unchanged. Existing transitions carry the count; no new
atomic operation or cache line is added. Concurrent maintenance can therefore
acquire-load stable empty/transitional retention without racing the separate
physical fields or touching payload. Stable canonical inspection requires the
atomic and external counts to agree; VM-uncertain quarantine publishes a
conservative extent class-capacity count.

Extent descriptor preparation spans 1 through 262,144 container pages without
changing the eight-byte format. Preparation divides the range into at most 512
chunk-local descriptor pages and proves every page accessible before ordinary
descriptor access. A live variable allocation publishes one exact
`SLOT_RANGE(page_count, requested_size, flags)` descriptor at its start page;
interior container pages remain `RETAINED`. Free therefore resolves exact
requested/usable length from external metadata and rejects an interior pointer
without a payload access. Empty retirement restores the complete external
retained-prefix shape. These are bounded extent slow paths with no payload
access; they add no virtual region or per-thread state.

The implemented 24-byte `nalloc_page_slot_runtime` composes retained-prefix
physical preparation once for medium and large policy routes. Both consume
exact variable page-slot ranges from one owner-local 24-byte cursor/container
record; generated extent classes supply the backing container only when that consume
epoch exhausts. Retained reuse at or below the physical high-water mark makes
no VM call. Failed payload commit quarantines the exact head/descriptors and
keeps the extent claimed because partial success is uncertain. Logical free
returns only the allocation start in external local/remote bitmaps. Empty
container retirement retains committed pages; physical reclamation is the
separate exact transaction described below.

After commitment, page-container preparation advises only complete
huge-aligned payload subranges when caller policy requests it. Large-route
containers request it immediately; the first 2-MiB medium container does not,
and later containers do only after exhaustion proves sustained demand.
Successful preference is recorded with the retained prefix and is not repeated
until that prefix grows. Advice is non-authoritative: failure does
not change allocation success, and no metadata or uncommitted stride tail is
included. Same-thread and cross-thread free touch only external metadata even
when the complete payload is inaccessible. Prepared local free is one ordinary
bitmap update and prepared remote free is one release OR. See
[implementation/page-slot.md](implementation/page-slot.md).

Non-4-KiB profiles remain wholly ordinary until they receive page-size-specific
extent geometry. An earlier 4-KiB-profile experiment selected a 1-MiB medium
ceiling. Reusing owner-local pages across
64/96/128/192/256-page phases retained 256 pages in one selected chunk versus
736 pages across five slots with the 256-KiB cutover. Keeping a 64-page
survivor while the other sizes churn retained 320 versus 736 pages. The 1-MiB
candidate was also 6--13% faster across both compilers and workloads in the
recorded run. The later preload phase/RSS matrix replaces that policy with the
2-MiB exhaustion-conditioned design above; the historical candidates remain
benchmarkable.
Requests above 1 GiB remain unsupported. See
[implementation/extent-class.md](implementation/extent-class.md) and
[implementation/extent-partition.md](implementation/extent-partition.md), plus
[implementation/allocation-policy.md](implementation/allocation-policy.md).

This deliberately trades some extent internal and virtual-space
fragmentation for a single-word claim protocol. Lock-free arbitrary best-fit
reservation across multiple chunk-bitmap words would require published helping
descriptors and is deferred until measurements justify its metadata, proof, and
code-size cost. Slabs and baseline medium runs never cross a chunk.

### 10.5 Publication and memory order

The authoritative chunk-leaf claim CAS uses acquire on success and relaxed on
failure. Returning an initialized chunk first publishes its stable lifecycle
and record state, then performs a release `fetch_or` on the authoritative leaf;
the next successful claimer therefore observes all preceding record writes.
Advisory summary repair may be relaxed because every candidate is validated by
the authoritative leaf before use.

A extent-head claimant acquire-release transitions `AVAILABLE -> INITIALIZING`
before reading retained physical fields, then release-publishes complete
immutable backing-container fields as `OWNED`. Exclusive container retirement
claims `OWNED -> RETIRING` before reading ordinary fields,
excluding losing transitions from a later generation's writes. Exact
rollback/retirement release-publishes `AVAILABLE`; uncertain work
release-publishes `QUARANTINED`. Retirement removes every segmented unit head
and returned-start route before releasing its backing extent claim.

Physical reclamation begins with an exact acquire claim of that released
extent bit, so it observes the preceding head/descriptor retirement and cannot
race a conforming claim. It then reuses the same acquire-release
`AVAILABLE -> INITIALIZING` head exclusion. After decommit, ordinary descriptor
writes and the zero physical prefix precede release-publication of `AVAILABLE`
and release-return of the extent bit. The next successful acquire claimant
therefore sees the complete fresh state. On VM uncertainty, descriptor writes
and head quarantine precede no pool release; the exact bit remains claimed.

Extent descriptor records are non-atomic and immutable during a live lifetime.
The claimed extent and exact head transition provide one transaction owner for
their validation and mutation. Every descriptor metadata page is
acquire-proved accessible before a read, and all pages are prepared before a
publication write. A valid application pointer handoff supplies cross-thread
synchronization before free; duplicate free and use-after-free remain invalid.

A page-slot remote return performs `fetch_or(release)` on only the
isolated remote line. The owner or exclusive reaper drains with
`exchange(0, acquire)`. Modification order assigns a racing bit to the current
or next drain, and the acquire observes the pointer handoff ordered before the
release. Owner-local bitmap and inactive-list writes remain ordinary because no
remote writer accesses those cache lines.

Lifecycle transitions that publish an owner, abandonment, or adoption use
release or acquire-release CAS as appropriate; observers use acquire before
reading the state named by that transition. A commit-unit initializer claims
`UNCOMMITTED -> COMMITTING` with acquire-release and release-publishes
`COMMITTED` only after the VM call and initialization succeed. Other threads do
not spin on `COMMITTING` or `ROLLING_BACK`. Failed initialization first
release-publishes `ROLLING_BACK`; only successful decommit restores
`UNCOMMITTED`. A failed or otherwise uncertain VM operation release-publishes
`QUARANTINED` instead of assuming failure atomicity.

Descriptor-page `COMMITTED` publication means only that the zero-initialized
metadata page is accessible. The owner writes a complete descriptor span
afterward and before application-level pointer publication. That later pointer
publication supplies the happens-before edge to a legitimate freeing thread;
descriptor records require no allocator atomic operation and remain immutable
until retirement.

Remote run return release-publishes an initialized external next ID through its
versioned MPSC-head CAS. Owner drain uses acquire CAS before following IDs or
changing the local page bitmap. The detailed thread-exit protocol must prove
that a final remote publication is observed either by the old owner or by the
single successful adopter. No design step may strengthen these operations to
sequential consistency without correctness need and benchmark evidence.

Version one may expose one node, but every API accepts a pool/node handle. There
is no mandatory singleton page heap. Stable ownership and first-touch place
payload naturally; optional `mbind`/Windows hooks remain backend operations.
Remote free never touches/migrates payload.

## 11. Allocation regimes

### Small

Requests through 32 KiB use generated slabs for the current 4-KiB C40 profile,
including power-of-two alignment through one page. Optimized overlap
measurements select this boundary: the owner-local slab lifecycle remains far
cheaper than the medium run lifecycle through the largest one-object class.
The boundary remains generated profile data rather than ABI.

### Medium

Medium is a policy route into the shared variable-page mechanism, not a second
run allocator. The generated policy carries two request-cutover candidates,
64 pages (256 KiB) and 256 pages (1 MiB), and currently selects the latter.
After an exhausted medium route, the shared transition prepares at least one
2 MiB generated extent-class container and publishes exact page-slot range descriptors
in the external shadow. Logical free and physical discard remain separate.
In-place `realloc` is limited to the current shared-container rules; other
cases allocate a replacement before moving user-visible bytes.

### Large

Large backing containers come from size-segregated extent classes in a dedicated
portion of the same geometry. Every extent is chunk-aligned and one atomic
availability bit represents the complete container; preparation never reserves
a multiword run piecemeal. A cold exhaustion transition maps the policy target
(2 MiB for medium, 16 MiB for large by default) to a generated extent class and claims
one extent. The owner then consumes exact request-sized page-slot ranges from
one cursor without another pool atomic until the container has no suitable
range. Very large physical details live in external heads.
Extent class size-only classification uses floor-log2 plus one comparison for the
alternating 1.5x/2x capacities; it does not divide or scan the extent class table.
General aligned routing starts at that candidate and checks only stricter
alignment compatibility on the cold container transition.
The implemented 256-KiB..1-GiB table, one-cache-line claim group, and shared
variable-slot runtime establish the mechanism boundary. Earlier mixed-lifetime
data selected a 1-MiB candidate; current sparse and sustained preload data
select 2 MiB with advice deferred until exhaustion.
Geometry or extent class exhaustion returns `ENOMEM`; an opaque
outside-window map is not baseline.

## 12. VM lifecycle

The injected C backend exposes page/huge-page query, aligned reserve, commit,
lazy discard, decommit, release, protect/guard, optional huge-page
prefer/avoid advice, and later optional NUMA and pressure hooks. The implemented
contract and measurements are recorded in
[implementation/vm.md](implementation/vm.md). Its guarded thirteen-region bootstrap
and fallback transaction are recorded in
[implementation/geometry-bootstrap.md](implementation/geometry-bootstrap.md).
Regions are `uintptr_t` base plus `size_t` length; conversion to pointers is
confined to platform-call edges.

Reservation is inaccessible and does not eagerly commit payload pages. Commit
makes a range read/write but leaves physical allocation demand-faulted. It may
cover already committed subranges: they preserve access and contents while
fresh subranges become accessible and zero. Lazy
discard keeps the range committed and accessible with contents allowed to
survive; decommit makes it inaccessible and guarantees fresh zeroes after
recommit. Retention is no operation. This keeps lifecycle state unambiguous to
the external page policy.

The Linux backend uses anonymous `mmap(PROT_NONE)` reservation, `mprotect` for
commit, `MADV_FREE` for lazy discard, and `MADV_DONTNEED` for decommit. The
latter discards anonymous contents and later access zero-faults. See
[madvise(2)](https://man7.org/linux/man-pages/man2/madvise.2.html).

The Windows backend uses `MEM_RESERVE`, `MEM_COMMIT`, `MEM_DECOMMIT`, and
`MEM_RESET` for lazy discard. See Microsoft
[VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)
and [Freeing Virtual Memory](https://learn.microsoft.com/en-us/windows/win32/memory/freeing-virtual-memory).

Empty pages enter node-local retained caches. Reclamation considers retained
thresholds, age, reuse/refault rate, manual purge, memory pressure, and 2 MiB
chunk/huge-page density. It does not immediately decommit every empty page.
Metadata persists until lifecycle marks a chunk unused; descriptor pages can be
discarded only when the described chunk is inactive.

Logical reuse precedes physical reclamation. When an owner cannot grow its
ordinary arena, small refill releases at most one proved-empty current slab
from a stale class and immediately retries the requested class. It stops as
soon as it has prepared capacity; complete empty-cache retirement remains a
maintenance operation. This path performs no VM call and prevents a
class change from growing or failing merely because retained pages are still
typed as old slabs.

The first page-container transition is also a portable phase boundary. If
the owner still has ordinary chunks, one cold pass retires consecutive empty
current/queue-head small slabs and then invokes the existing exact retention
mechanism only for complete 512-page chunks. The zero retained target,
4,096-page page cap, 512-page minimum run, and eight-run cap bound the pass to
one owner arena and at most eight VM calls. A live small object keeps its slab
and containing chunk out of the physical selection. The pass uses no payload,
timer, pressure probe, new state, or platform-specific policy. It occurs only
while the zero/exhausted variable state is being replaced; the published
container cursor starts the next repeated epoch without another retention
check. VM decommit remains fallible and failure-atomic under the exact
transaction below.

Pressure observation is outside allocator fast paths. The experiment-only
cgroup-v2 model parses bounded caller input and derives headroom plus explicit
`high`/`max`/OOM event deltas without turning PSI movement into an unmeasured
policy. Its Linux probe can bracket a child workload in an already delegated
cgroup. It adds nothing to the production DSO; the current unbounded read-only
host result deliberately selects no default. See
[experiments/cgroup-pressure.md](experiments/cgroup-pressure.md).

The implemented baseline records physical payload state in the already-dense
eight-byte descriptor rather than reserving another one-bit-per-page shadow.
An owner captures at most 512 descriptors while holding the matching logical
page bits. `UNUSED`, `RETAINED`, and `QUARANTINED` therefore remain available
when payload is inaccessible. This adds zero metadata bytes and no geometry
region.

The implemented ordinary-page eager transaction operates on one exact
owner-exclusive all-`RETAINED` run of 1--512 pages. It exact-claims the free
page bits before VM work, issues one contiguous decommit, publishes `UNUSED`
only after success, and then returns the page bits. A failed or uncertain VM
operation publishes `QUARANTINED` and retains the exact logical claim. It never
decommits a selectable `RETAINED` page in place, accesses payload, or waits for
another allocator thread. The OS operation may block under Section 2.1.
Decommit success or uncertainty clears that chunk's successful huge-page
advice hint because the prior backing can no longer be assumed; a later fully
dense refill may advise the complete huge-aligned range again.

The exact transaction remains mechanism rather than retention policy. Above it,
an implemented eight-byte read-only policy supplies a soft retained-page limit,
per-pass page and run budgets, and a minimum retained-run length. One
owner-exclusive call validates and captures the complete eight-chunk arena
before its first VM operation. It selects fully retained chunks first, then
descriptor-order partial runs. A fully retained 512-page chunk is not split
merely to meet a smaller soft excess: preserving complete backing and future
huge-page opportunity takes priority over satisfying a soft byte target.

The scan uses a 64-byte stack summary containing compact chunk IDs and adds no
persistent metadata. It is bounded by 4,096 owner pages, eight exact
transactions, and at most 4,096 selected pages per pass. Canonical validation,
capture, partial selection, and the exact mechanisms together can inspect at
most roughly five complete owner arenas' worth of descriptors in the worst
case; this is deliberately cold work, not a malloc/free path. The result
reports observed, attempted, and reclaimed pages/runs and distinguishes no
work, successful target satisfaction, bounded partial progress, quarantine,
and invalid state. Exact failure quarantine remains owned by the mechanism.

Outside that conservative first cross-regime boundary, the caller still
supplies quiescence and explicit physical policy. Automatic periodic policy and
Linux/Windows pressure adapters are deferred until time/RSS comparisons justify
a portable retained floor and cadence. The lock-free
maintenance request/report transport, stateless coordinator, checked process
composition, explicit Linux hard-purge step, and owner-cache retirement before
observation are implemented. Default thresholds, RSS/pressure integration,
multi-node publication, and automatic scheduling remain later Phase 6 work.
Logical free therefore still completes without a VM operation. A stopped or
absent reclaimer merely increases retained memory and cannot prevent another
thread from using already available memory. Allocation may perform its own VM
call when no provisioned capacity remains, under the limited progress contract
in Section 2.1. Exact mechanism details are in
[implementation/retained-reclamation.md](implementation/retained-reclamation.md);
selection details and measurements are in
[implementation/retention-policy.md](implementation/retention-policy.md), and
process invocation is in
[implementation/process-reclamation.md](implementation/process-reclamation.md).

Unified medium/large page containers have a separate implemented inverse
transaction because their logical availability is a shared generated extent-class bit,
not an owner-local ordinary-page bitmap. Policy supplies one empty extent
anchor and a hard page cap. Reclamation exact-claims its authoritative pool bit
with acquire, safely rejects a zero/over-cap physical prefix without VM work,
claims an eligible `AVAILABLE` head as `INITIALIZING`, validates the complete
external `RETAINED`/`UNUSED` prefix shape, and decommits the physical prefix in
one VM call. Success publishes every descriptor `UNUSED`, a zero physical
prefix, the exact reclaimed-page output, and finally release-returns the pool
bit. Uncertain VM work publishes the whole extent and head `QUARANTINED` and
retains the exact claim. This is O(64..262,144 pages), makes no payload access,
adds no metadata, and changes no allocation/free path. See
[implementation/page-slot.md](implementation/page-slot.md).

The implemented shared-extent policy adds no persistent directory. Its
eight-byte limits bound a hard page goal, inspected extents, and exact reclaim
calls. A four-byte caller cursor walks the flattened pool backward, wrapping
only through extent classes whose whole extent can fit the goal; monotone generated extent-class
arithmetic excludes larger extent classes before per-extent inspection. This prefers
more released pages per VM call and resumes later passes instead of restarting
at the largest extent. Relaxed availability snapshots and acquire head-state
loads are advisory filters only. Policy never reads non-atomic physical fields;
the exact acquire claimant remains the sole ownership proof. A race is skipped,
never waited on. The 16-byte report returns bounded progress for aggregate
policy. Details and scan/decommit measurements are in
[implementation/extent-retention.md](implementation/extent-retention.md).

One separate caller-driven observation snapshots every generated group and
scans extent heads only in groups whose monotonic `searched` bit says an
allocation claim has ever considered that group.
It counts `AVAILABLE` committed prefixes as retained, and counts unavailable
`AVAILABLE`, transitional, corrupt, or quarantined prefixes in a protected
subset. `LIVE`/`OWNED` committed pages are useful container backing and are not
reported as whole-empty-extent retention. Untouched head metadata remains
uncommitted and is skipped, so measuring retention does not manufacture
metadata RSS or faults. The scan is lock-free, bounded by 1,510 group snapshots
plus 386,560 extent positions at G16, reuses four bytes of group padding, and
reads neither payload nor non-atomic head fields. Repeated allocation/free is
unchanged; cold first group search adds a relaxed summary store. The summary is
monotonic and advisory, while the exact head/pool acquire remains authoritative.

The stateless node planner treats stable ordinary-owner slots followed by the
one shared extent pool as bounded retention participants. Each supplies
observed pages, a protected floor, and eligibility. Two linear owner scans plus
constant shared work proportionally apportion one 64-bit node limit into
16-bit owner policy limits and one 32-bit shared retained-page limit. The
coordinator subtracts that limit from the observed shared count to form the
bounded shared scanner's per-call reclaim goal. The complete G16 ceiling is
553,644,032 pages. Inputs and outputs are caller-owned, invalid input does not
mutate output, and the planner adds no persistent state, atomic, VM operation,
payload access, or allocation/free-path instruction. A separate implemented
level-triggered request/report transport publishes report requests in O(1),
binds reclaim limits to owner-token generations in O(owner slots), and accepts
late reports only for the matching request and token generations. One bounded
collection pass converts matching reports into the planner's compact owner
array; missing or changing live owners are conservatively charged at full
capacity and never awaited. Repeated prepared allocation and all free paths are
unchanged; only the already-cold exhausted-allocation transition checks the
request hint. Details are in
[implementation/node-retention-budget.md](implementation/node-retention-budget.md)
and [implementation/node-maintenance.md](implementation/node-maintenance.md).

One stateless coordinator step branches on the existing request kind. `NONE`
publishes `REPORT`; `REPORT` performs one owner collection and one shared
observation, completes only when that fresh total meets the target, or
otherwise plans/publishes `RECLAIM` and invokes at most one bounded shared
pass; `RECLAIM` collects owner outcomes and publishes the next `REPORT`. It
does not complete from potentially stale post-reclaim reports. The request
generation, caller-owned owner arrays, and four-byte shared cursor are the only
state. A paused owner or extent is charged/skipped, never awaited. This
composition adds no allocator metadata or normal allocation/free work. Details
and measurements are in
[implementation/node-reclamation.md](implementation/node-reclamation.md).

The immutable allocation runtime now exposes the policy through one explicit
checked owner-reclamation boundary and one prepared registered-owner request
boundary. Before either REPORT or RECLAIM, the requested boundary reconciles
the live owner's complete page-container chain, drains remote slab bitmaps,
and linearly retires consecutive empty current/queue-head slabs while keeping
interior unlink bounded to one per live-current class. It then observes or
reclaims only the ordinary
arena; shared empty extents remain the node coordinator's separate exact
mechanism. The live owner never reconstructs its containers from the shared
pool. Details and composition cost are in
[implementation/runtime-reclamation.md](implementation/runtime-reclamation.md)
and logical-cache details are in
[implementation/owner-cache-retirement.md](implementation/owner-cache-retirement.md).

The initial [discard experiment](experiments/discard.md) requires telemetry to
distinguish three physical states:

```text
retained dirty       resident and immediately reusable
lazy reclaimable     MADV_FREE/MEM_RESET issued; may remain resident
eagerly discarded    DONTNEED/decommitted; zero/fault on reuse
```

On the measured Linux host, `MADV_FREE` retained RSS and contents without
pressure but still made a later write scan slower than retained reuse.
`MADV_DONTNEED` removed RSS immediately and caused one write fault per 4-KiB
page. Thus a lazy-discard byte is not reported as released RSS, and policy must
not eagerly discard pages likely to be reused. Eager discard establishes an
externally recorded fresh-zero state.

The initial production THP policy advises only a fully committed allocator
chunk after all 512 external descriptors are published. On 4-KiB profiles that
chunk is 2 MiB; other platforms use queried page and huge-page sizes and advise
only the complete huge-aligned payload interior. One owner-local padding byte
records successful advice, so the operation occurs at most once per chunk
ownership lifecycle and never enters malloc/free fast paths. `MADV_HUGEPAGE`
is a preference rather than proof of physical backing, and advice failure does
not fail allocation. Details and measurements are in
[implementation/huge-page.md](implementation/huge-page.md).

The initial real-runtime workload confirms that reclaiming 4-KiB holes can
split a huge page. Keeping one 256-KiB survivor and decommitting 448 pages
reduced RSS from 2 MiB to 256 KiB, but immediate refill incurred 448 minor
faults and had not regained huge backing at the immediate observation. A whole
empty chunk fell from 2 MiB RSS to zero and its immediate dense refill incurred
one fault and regained huge backing. Whole chunks therefore receive initial
selection priority; sparse-hole policy still requires pressure, age, refault,
delayed-collapse, and TLB measurements. Eight consecutive cycles reproduce the
same one whole-chunk fault or 448 sparse-hole faults after every explicit
reclaim. Retained/reclaimed states remain physically unchanged through a
one-second idle delay without pressure. The sparse refill eventually regained
huge backing after a measured 30-second wait, but only after the application
had paid the base-page faults. See
[experiments/retention-workloads.md](experiments/retention-workloads.md) and
[experiments/retention-delay.md](experiments/retention-delay.md).

The full eight-chunk owner workload demonstrates exact whole-chunk ceiling
control: retaining N chunks leaves exactly N * 2 MiB of RSS and huge backing,
while immediate dense refill takes exactly 8 - N huge-page faults. This proves
the existing compact policy can enforce a caller-supplied owner budget without
new metadata, but it does not choose how a process/node budget is apportioned
among owners. See
[experiments/retention-ceiling.md](experiments/retention-ceiling.md).

Targeted `MADV_PAGEOUT` measurements safely approximate kernel selection
without inducing host-wide pressure. Pageout dropped mapping RSS for both
retained-dirty and `MADV_FREE` payload. Retained pages preserved content but
still faulted on reuse and did not immediately regain THP backing; lazy pages
returned zero and paid the same write-fault count as eager discard. On this
WSL2 host, `mincore` continued to mark retained/pageout pages resident while
`smaps` reported zero RSS and later access faulted, so it cannot be the sole
working-set signal. See
[experiments/targeted-pageout.md](experiments/targeted-pageout.md).

The aggregate node budget is implemented as a stateless two-pass planner over
caller-owned compact observations. It counts ineligible owners against the
node limit, preserves caller-supplied hot floors, and uses cumulative
proportional apportionment without sorting or quadratic remainder work. It adds
no persistent metadata or allocation/free-path work, and invalid input is
rejected before any output policy is written. The implemented level-triggered
transport uses one cold node line and two words of former padding per owner;
request and owner-token generations reject late and reused-slot reports without
waiting. Owners now consume requests only after prepared allocation state is
exhausted: the common out-of-line transition performs one relaxed hint load,
then the requested path uses the full acquire protocol and publishes pages
remaining. No local allocation/free or remote-free path changes. Node-wide
collection now charges missing or paused live owners at their complete bounded
capacity, while matching active reports remain eligible for the existing
planner. Unified medium/large variable
containers retain physical prefixes under the separate extent-head lifecycle.
Their exact transaction and bounded caller-driven scan policy are implemented;
concurrent shared observation and bounded aggregate scheduling are also
implemented. The
planner contract, measurements, and production ceilings are in
[implementation/node-retention-budget.md](implementation/node-retention-budget.md),
transport details are in
[implementation/node-maintenance.md](implementation/node-maintenance.md), and
bounded scheduling is in
[implementation/node-reclamation.md](implementation/node-reclamation.md).
Explicit huge pages remain specialized large-allocation work.

## 13. Mechanism versus policy

Stable mechanisms:

- VM backend;
- geometry and compact IDs;
- allocator-agnostic shadow mapper;
- fixed/hierarchical bitmaps;
- thread-owned slab primitive;
- remote-return bitmap/drain;
- atomic chunk claim plane and lifecycle publication;
- reusable atomic whole-slot claim/return and generated extent-class geometry;
- exact shared variable-extent retained-prefix reclamation;
- immutable policy-driven small/medium/page-slot mechanism composition;
- owner-local chunk page arena;
- cache-line-isolated owner lifecycle, level-triggered abandoned set, and
  immutable owned-chunk manifest;
- guarded arithmetic owner-registry placement and compact-token routing;
- lock-free registry range allocation and range-aware abandoned discovery;
- compact node-backed owner registration and nonblocking final slot reuse;
- generation-tagged node maintenance requests and token-exact owner reports;
- stateless owner/shared node scheduling and checked process composition;
- owner request consumption at the common exhausted-allocation transition;
- stable-domain abandonment, validated recovery, rejection rollback, and
  exact-domain quarantine;
- prepared slab consumption with isolated local/remote return bitmaps and
  bounded owner drain;
- empty-only abandoned-slab drain/reabandon/reclamation with resumable cold
  reaper state;
- hierarchical page/run allocation;
- generated size-class mapper interface;
- counter-free exact owner/extent statistics snapshots.

Replaceable policies:

- geometry profile, class/shape table, allocation thresholds;
- active/partial slab count, drain threshold;
- density thresholds/hysteresis and abandoned scan cadence;
- empty retention/discard and huge-page preference;
- bounded shared-extent page/scan/call limits and descending cursor;
- NUMA placement and bounded cross-node fallback;
- C++ specialization tiers;
- hardened protection.

Policy calls mechanism. Mechanism does not call a global policy singleton.
Compact configuration tables let benchmarks link variants without source edits.

## 14. APIs

### 14.1 C

The initial Linux Phase 7 DSO now exposes the prefixed symbols from
`libnalloc.so`:

```c
void *nalloc_malloc(size_t size);
void *nalloc_calloc(size_t count, size_t size);
void *nalloc_realloc(void *pointer, size_t size);
void  nalloc_free(void *pointer);
void *nalloc_aligned_alloc(size_t alignment, size_t size);
int   nalloc_posix_memalign(void **out, size_t alignment, size_t size);
int   nalloc_purge(void);
```

The same translation unit exports `malloc`, `calloc`, `realloc`, `free`,
`aligned_alloc`, and `posix_memalign` as exact aliases, so the prefixed and ELF
interposition names do not clone semantic or hot-path code. This first target
is a constrained startup-preload measurement preview, not yet arbitrary-process
compatibility. Bootstrap recursion fails promptly, foreign frees are ignored,
foreign realloc fails, and automatic TLS teardown, `fork()`, `dlopen()`/unload,
and bootstrap-contention fallback remain explicit gates. See
[implementation/allocator.md](implementation/allocator.md).

`nalloc_purge` advances one already-bootstrapped process reclamation generation.
It uses a hard zero-page target but remains bounded and cooperative: `PENDING`
asks the caller to invoke it again after owners have reached cold safe points,
and `BUSY` returns immediately when another caller owns the coordinator. It
does not bootstrap, register a thread, wait for another thread, access payload,
or add work to allocation/free. One isolated 64-byte BSS line owns the claim
and persistent shared scan cursor; 65,520 bytes of owner scratch live only in
the outlined successful-call stack frame. See
[implementation/process-reclamation.md](implementation/process-reclamation.md).

The reusable bootstrap mechanism is independent of ELF symbols:

```c
nalloc_process_runtime_bootstrap(backend, preferred_profile, process);
nalloc_process_runtime_is_published(process);
nalloc_process_reclamation_step(process, policy, owner_observations,
                                owner_policies, shared_cursor, report);
nalloc_process_runtime_release(process);
```

On the 64-bit target, the nonmovable 960-byte process root composes one
geometry, ordinary node pool, extent pool, forty compact density values, and the
small/variable-slot/allocation contexts. It lives in allocator-private data;
mutable node and allocation metadata remains in separately guarded mappings.
The DSO CAS-elects one bootstrap owner and release-publishes only a canonical
root. Registered threads use the 448-byte state in initial-exec TLS. The
allocator entry layer appends one 24-byte recent-slab return lane, for 472 TLS
bytes total; the reusable explicit-context state remains pointer-free. The
relaxed global slot-hint RMW occurs once per thread, while ordinary local
malloc/free after registration does not read the singleton publication word.

```c
void *nalloc_allocate_runtime(size_t size, size_t alignment, unsigned flags);
void  nalloc_deallocate_runtime(void *pointer);
void  nalloc_deallocate_known_class(void *pointer,
                                    nalloc_class_id class_id);
```

Lower layers expose class/slab/page operations only to policy and never call
public allocation. `calloc` checks multiplication; fresh-zero state may avoid
clearing. `realloc` uses descriptor-derived usable size, never a header.
`aligned_alloc` requires a power-of-two alignment and exact size multiple;
`posix_memalign` instead accepts any size and requires a power-of-two multiple
of pointer size. The latter returns `EINVAL` for a malformed alignment and
`ENOMEM` for allocation failure without changing its output pointer.

Each production API validates its distinct public contract exactly once before
thread registration or allocator mutation. The two aligned APIs then enter one
out-of-line trusted boundary that normalizes zero size, enforces the one-GiB
production ceiling, obtains registered thread state, allocates, and prepares
return routing. It returns a nonzero payload address or zero; after ABI
validation every remaining public failure is `ENOMEM`, and the guarded payload
geometry can never return address zero. The reusable explicit-context APIs
retain their independent defensive contracts for untrusted mechanism callers;
Release DSO section collection excludes those wrappers because the production
API does not call them. This is a deployment reachability distinction, not an
excuse to omit validation at an untrusted reusable boundary.

The internal engine continues to expose explicit ownership and lifetime for
tests, mechanisms, and non-interposing benchmark binaries:

```c
nalloc_thread_register(runtime, start_slot, thread);
nalloc_small_allocate(thread, layout, size, &address);
nalloc_small_allocate_class_transition(runtime, thread, size_class, &address);
nalloc_small_deallocate(thread, layout, address);
nalloc_thread_close(runtime, thread);
```

Phase 5 adds an immutable composition boundary over those same mechanisms:

```c
nalloc_allocation_allocate(runtime, thread, size, alignment,
                                     &address);
nalloc_allocation_allocate_registered(runtime, thread, size, alignment,
                                      &address);
nalloc_allocation_try_allocate(runtime, thread, size, alignment,
                                   &address);
nalloc_allocation_deallocate(runtime, thread, address);
nalloc_allocation_try_deallocate(runtime, thread, address);
nalloc_allocation_try_usable_size(runtime, address, &usable_size);
nalloc_allocation_calloc(runtime, thread, count, size, &address);
nalloc_allocation_try_calloc(runtime, thread, count, size, &address);
nalloc_allocation_reallocate(runtime, thread, old_address, size,
                                      &address);
nalloc_allocation_try_reallocate(runtime, thread, old_address, size,
                                    &address);
nalloc_allocation_aligned_alloc(runtime, thread, alignment, size,
                                          &address);
nalloc_allocation_try_aligned_alloc(runtime, thread, alignment, size,
                                        &address);
nalloc_allocation_posix_memalign(runtime, thread, alignment, size,
                                           &address);
nalloc_allocation_try_posix_memalign(runtime, thread, alignment, size,
                                         &address);
nalloc_allocation_try_owner_statistics_snapshot(runtime, owner,
                                                     &owner_statistics);
nalloc_allocation_try_extent_statistics_snapshot(runtime,
                                                     &large_statistics);
```

The 24-byte context contains three immutable pointers and adds no allocator
state. Trusted allocation maps policy once and inlines the small-slabs hit;
the distinct small fixed-slot and variable-page fast paths converge on one
out-of-line exhaustion dispatcher. That dispatcher performs one regime
dispatch: small consumes the already-selected class directly, while non-small
consumes an exact page count and the generated default medium ceiling. Neither
route repeats the general size/alignment classifier. Canonical routes are
created only after already-published local capacity is exhausted; the common
slow consumer does not revalidate them. Medium and large then select only a
container target before entering the same variable-slot transition. Zero maps
to class zero on the active-table path and is normalized to one byte only by a
true transition. There is no second general allocator transition or size-remapping small refill API. The
registered symbol owns one generic C copy of the machinery, while the header
inline remains available for later fixed-class C++ specialization. Free derives
the dense descriptor kind arithmetically. Usable-size lookup returns slab stride
or the committed page-rounded medium/large span using only external metadata.

Trusted internal result translation follows the same prepared-state rule. A
mechanism returns one of its complete, closed outcome enum; the consumer does
not clamp or structurally validate that value again. Identical outcome prefixes
copy directly, fixed offsets use compile-time-asserted arithmetic, and genuinely
irregular cold mappings use a complete compact read-only table. Public,
foreign-pointer, and independently callable validating boundaries retain their
checks. The current tables total 28 source bytes and live in read-only allocator
data; they add no TLS, mutable metadata, payload access, synchronization, or
per-hit malloc/free work. Ordinary returns use compound literals. A local
two-byte packing function is permitted only when both Release compilers inline
it and retained symbol/section evidence shows a text reduction; it is not a new
result abstraction or policy boundary.

Statistics add no state to that context. One call scans a supplied quiescent
owner's at-most-eight ordinary chunks; the other scans the complete quiescent
fixed extent partition. Splitting the scopes avoids adding a global pointer list
for owner-local arenas. Outputs are caller-owned and failures leave them
unchanged. See
[implementation/allocation-statistics.md](implementation/allocation-statistics.md).

GNU/Clang Release objects use per-function/data sections and the Linux allocator
DSO discards sections outside its production reachability graph. This is a link
boundary, not permission to retain obsolete allocation paths: retired wrappers
are removed from source. The reusable static core remains complete, including
explicit thread close/reaping, retention, diagnostics, and reference mechanisms
that have independent callers and tests but are not yet scheduled by the
constrained allocator entry layer.

Calloc checks multiplication on both boundaries and zeroes caller-visible bytes
without changing allocation bookkeeping. It may skip a medium/large clear only
immediately after complete publication, while an external descriptor proves
that allocation's complete physical lifetime fresh and zeroed. Slab slot reuse
always clears, and retirement conservatively removes a live span's zero proof.
Realloc reuses existing class/page capacity without payload access. A variable
page-slot allocation remains in place when the new request fits its published
page-rounded capacity. Physical page-count changes allocate, copy the
metadata-derived capacity, and retire the old object only after allocation
succeeds; the removed ordinary-chunk medium engine is no longer retained solely
for adjacent in-place reshaping. Replacement-allocation failure preserves the
old object and output address.

Aligned allocation reuses that one registered allocation symbol after applying
the distinct C or POSIX validity rule. C fundamental power-of-two alignments
below pointer size are accepted because malloc already provides stronger
alignment. POSIX requires a multiple of `sizeof(void *)`. Syntactically valid
requests outside the 1-GiB production ceiling are allocation failures rather
than invalid alignment. Validation failure does not change output. Alignments
through a page use compatible slab classes/page ranges; larger alignments select
fixed-geometry extent classes without an interior-pointer header.

Direct operations require a canonical registered owner thread, supported
size/alignment, and (for free/realloc) a valid live allocation base. Calloc
still checks multiplication because overflow is part of its semantic contract.
Aligned operations similarly check their public alignment/size relationships.
Checked cold boundaries validate context and exact pointer state. The explicit
API is not a second public allocator API; the Phase 7 adapter owns bootstrap,
TLS, recursion, teardown, and normal C ABI semantics. The initial adapter has
not yet completed every compatibility gate listed above.

### 14.2 C++

The compiled adapter provides scalar/array, sized, aligned, sized-aligned, and
nothrow new/delete variants. Throwing new implements new-handler behavior and
throws `std::bad_alloc` only from its exception-enabled translation unit; the C
core returns null.

```cpp
template<std::size_t Size, std::size_t Alignment>
void* allocate_fixed();

template<class T> T* allocate_object();
template<class T> void deallocate_object(T*) noexcept;
```

Typed allocation returns raw storage; construction stays separate. An optional
`nalloc::allocator<T>` supports allocator-aware libraries.

Specialization tiers:

1. Measured hottest classes inline TLS/bitmap/address logic.
2. Other small classes constexpr-select then call one shared class function.
3. Medium/large prepared attempts stay compact and inline; alignment, prepare,
   refill, VM, retirement, and all other slow paths are out of line/noinline.

There are at most class specializations, never per-`T`. Global replaceable
operators remain ABI boundaries; ordinary `new T` constant propagation depends
on optimization/LTO, while explicit helpers guarantee compile-time selection.
Sized delete skips runtime size-to-class mapping, but still performs arithmetic
descriptor lookup to recover slab anchor and owner routing. Speed and `.text`
are both gates.

## 15. Source and build architecture

```text
include/nalloc/nalloc.h          public C API
include/nalloc/nalloc.hpp        narrow C++ API
src/base/                        bits, atomics, IDs, attributes
src/geometry/                    address and shadow mapping
src/vm/                          platform-neutral VM contract
src/platform/posix/              mmap/madvise backend
src/platform/windows/            VirtualAlloc backend
src/page/                        chunks and run bitmaps
src/slab/                        local/remote mechanisms
src/policy/                      size, density, reclaim, NUMA
src/runtime/                     regime dispatch and C API
src/cxx/                         new/delete adapter
src/interpose/                   optional interposition
generated/                       checked-in class tables
tests/                           GoogleTest suites
benchmarks/                      Google Benchmark/workloads
tools/                           generators/report tools
cmake/                           adapted Latte helpers
```

CMake 3.24+, Ninja presets, CTest, and targets such as `nalloc_geometry`,
`nalloc_vm`, `nalloc_bitmap`, `nalloc_page`, `nalloc_small_slab`, `nalloc_core`,
`nalloc_cxx`, and optional `nalloc_interpose` are planned. Namespaced aliases
serve consumers. Small libraries/object targets let primitive tests run without
initializing/interposing the allocator.

Core uses `c_std_17`, no extensions, hidden internals, target warnings. Public
C++ requires C++17. Normal C++ allocator targets disable RTTI/exceptions; the
throwing adapter alone enables exceptions. Consumer flags are not modified.

Presets from the beginning: `dev` (GoogleTest), `sanitize` (ASan+UBSan component
tests), `tsan` (protocol tests), `benchmark` (Google Benchmark/comparisons), and
`tidy` (dependency-aware C/C++ tidy). Sanitizers test mechanisms with system
allocation; full interposition has dedicated processes to avoid conflicts.

GoogleTest/Benchmark are pinned with `FetchContent` and support system/offline
packages. They fetch only when enabled. The adapted Latte formatter covers C and
C++; tidy sets both language properties. Formatting initially uses Latte's
LLVM-derived two-space, 80-column style.

## 16. Comparison with current jemalloc and TCMalloc

Checked 2026-08-24 against jemalloc `dev`
`e36a0fa5bc1e1090362505ac4af4408466ba5163` and Google TCMalloc `master`
`1951a624018424a44a41c566377d4af700a4dab7`.

| Topic | nalloc | jemalloc | Google TCMalloc |
|---|---|---|---|
| Small organization | Stable thread-owned class slab/local bitmap | Arena bins/slabs plus thread caches | Size classes, default per-CPU front end, transfer/central caches and spans |
| Fast cache | One `slab[class]` ID; no object-pointer array | Per-thread cache-bin pointer stacks | Per-CPU pointer arrays via rseq; legacy per-thread freelists |
| Free state | External local plus isolated atomic remote bitmap | External slab bitmap in `slab_data_t`/`edata_t` | Span bitmap for bounded counts; otherwise compressed indices in free objects |
| Payload metadata | Forbidden, including freed slots | Slab/extent data and tcache stacks external; normal free need not create payload nodes | Some central Span freelists write free-object storage; front end is external |
| Pointer lookup | Fixed-window arithmetic to 8-byte descriptor | `emap`/rtree for unsized free | Compile-time pages plus 2/3-level radix pagemap to Span |
| Remote free | Direct one-atomic bitmap to stable owner | Freeing-thread tcache, later arena/bin batch flush | Current CPU/thread cache, later transfer/central batches |
| Local atomics | None on ordinary alloc/free | Tcache thread-local | Per-CPU rseq avoids lock/atomic critical sequence; legacy is local |
| Page-pool synchronization | Lock-free chunk claim; page bitmap is owner-local | Shared arena/extent synchronization outside tcache | Central/pageheap synchronization outside per-CPU front end |
| Sharing | Owner-local and remote-shared lines separated | Local tcache; shared arena/bin refill/flush | Per-CPU metadata shared through rseq; central synchronization on batches |
| Reclamation | Density policy plus retained cache | Dirty/muzzy decay, background purge, extent/HPA machinery | Legacy pageheap or hugepage-aware Temeraire |
| Density | Object/page/RSS metrics; sparse slabs stop allocations | Mature size/slab/extent policies and decay | Span utilization and hugepage filler explicitly pack pages |
| NUMA | Node pools in initial API shape | Arenas reduce contention; not the same stable-owner routing | Per-CPU frontend; not the same stable-thread slab model |
| Metadata footprint | 8 descriptor bytes/native payload page (0.195% at 4 KiB) plus sparse per-slab/run shadows; target is measured resident bytes | Mature compact extent/slab metadata plus configurable tcache/arena overhead | Span/pagemap plus configurable per-CPU/thread pointer-cache capacity |
| Code footprint | Explicit hot `.text` and specialization budgets; small feature baseline | Broad mature feature/configuration surface | Broad highly optimized rseq, sampling, transfer, and hugepage machinery |
| Scope | Deliberately constrained, compact IDs/shadows | Broad configuration, hooks, profiling, stats, platforms | Sophisticated rseq, sampling, caches, hugepage backend |
| Cold free | No bookkeeping payload access | External tcache/bitmap; optional junk fill touches | External frontend, but central freelist may write free object by representation |

jemalloc's unsized fast free obtains context through `emap`, while sized free
can construct context directly in common cases. Cache bins are external pointer
stacks and slab allocation uses external extent data. Primary sources:
[jemalloc.c](https://github.com/jemalloc/jemalloc/blob/dev/src/jemalloc.c),
[cache_bin.h](https://github.com/jemalloc/jemalloc/blob/dev/include/jemalloc/internal/cache_bin.h),
[slab_data.h](https://github.com/jemalloc/jemalloc/blob/dev/include/jemalloc/internal/slab_data.h),
and the [jemalloc manual](https://jemalloc.net/jemalloc.3.html).

TCMalloc's documented default is per-CPU caching via restartable sequences;
pointers batch through transfer/central caches and its pagemap is radix-based.
Its hugepage backend explicitly packs used pages, a strong precedent for
physical density. Primary sources: TCMalloc
[design](https://google.github.io/tcmalloc/design.html),
[Span source](https://github.com/google/tcmalloc/blob/master/tcmalloc/span.cc),
and [Temeraire](https://google.github.io/tcmalloc/temeraire.html).

No individual mechanism is claimed as novel. Classes, slabs, bitmaps, compact
indices, shadows, ownership, remote aggregation, hierarchical bitmaps, decay,
and hugepage packing have precedent. The experiment is their combination under
strict constraints: arithmetic shadows, no allocator state in payload, stable
live ownership, separate owner/remote lines, pointer-free TLS, and explicit
RSS/code budgets.

> Hypothesis: this constrained combination may approach TCMalloc-class small
> allocation performance with less resident metadata/code and a denser physical
> working set.

It remains false until benchmark gates demonstrate it.

## 17. Observability and benchmark contract

Disabled instrumentation adds no hot writes. Snapshot APIs report reserved,
committed, resident-estimated, retained dirty, lazy reclaimable, eagerly
discarded/decommitted, live requested/usable, payload/metadata, density
categories, remote pending, faults, and per-node data.

Comparisons run as separate identical seeded processes against system malloc,
current jemalloc, current Google TCMalloc where available, and nalloc policies.

Workloads include single/multithread scaling; same-owner/all-remote;
producer-consumer, fan-in/out; random/realistic sizes; short/mixed/long lifetime;
burst/idle/refault; sparse survivors; medium/large/aligned/realloc; and NUMA
local/cross-node patterns.

Metrics include throughput, cycles/op and latency tails; minor/major faults;
RSS/PSS, committed and retained; object/page/RSS fragmentation; resident
metadata/live MiB; cache, branch, TLB, LLC and HITM counters; atomic contention;
`.text`/hot symbols; and C++ fixed-path assembly.

Primitive Google Benchmarks exist before full malloc:

```text
shadow lookup; ID/address conversion; size mapping; local bitmaps;
remote fetch_or; remote drain; hierarchical page/run search;
descriptor decode; reciprocal slot arithmetic
```

A cold-free test evicts/discards a still-valid anonymous payload page, frees the
object, and measures residency/faults while accounting for competitor debug
filling. Harness control data is preallocated; warmup/measurement are separated;
interposed allocators run in child executables. Seeds, affinity, kernel, CPU,
page/THP state, allocator revisions, and compiler flags are recorded.

## 18. Correctness strategy

GoogleTest suites cover mechanisms independently:

- geometry boundaries and multiple page sizes;
- every descriptor kind/encoding;
- every request/alignment class boundary;
- shapes, masks, reciprocals, exact slot starts;
- bitmap zero/full/partial/multiword cases;
- exhaustive modeled remote-set/drain interleavings;
- randomized atomic producer/drainer stress;
- atomic chunk-claim races and stale-summary repair;
- stalled-thread injection after every claim, commit, publish, retire, and
  abandonment transition, with system-wide progress checks;
- duplicate detection and owner exit races;
- empty-only reuse and token non-aliasing;
- page-range split/coalesce and summaries;
- decommit/recommit with external metadata intact;
- VM error injection/rollback;
- API overflow, alignment, realloc, and new-handler semantics.

Stress tests use an independent shadow model, randomized transfers/lifetimes,
and verify unique live addresses/content. TSan and ASan/UBSan test components
without nalloc interposition. Full interposition uses dedicated debug and
unsanitized processes. A small exhaustive scheduler/model is required for
remote bitmap and abandonment before optimization. Disassembly checks are
size/invariant snapshots, not byte-exact tests.

## 19. Initial non-goals

- moving objects or live slab migration;
- production allocation stack profiling;
- arbitrary user arenas or unbounded heap windows;
- defense against arbitrary instruction execution;
- parity with every jemalloc/TCMalloc extension;
- fixed claims that candidate classes/thresholds are optimal.
- strict nonblocking guarantees for operating-system calls and page faults;
- lock-free arbitrary multi-chunk contiguous-run allocation before measurements
  justify a helping protocol.

These exclusions make fast-path and code-footprint constraints credible.
Features require measured benefit while preserving a simple baseline.
