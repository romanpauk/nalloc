# nalloc implementation roadmap

Status: constrained Phase 7 Linux `libnalloc.so` checkpoint with shared
16-MiB page containers production-connected for fixed-slot small slabs and
variable-page medium/large allocations. Exact page bitmaps replace the former
bounded returned-range cache, and the production small path no longer acquires
ordinary chunks. The checkpoint's sanitizer, portability, assembly, footprint,
and focused allocator-comparison gates pass. Broader application measurements,
multi-node publication, and pressure adapters remain, 2026-09-02

Current boundary: all requests through 16 MiB draw from owner-local untyped
16-MiB containers. Eight existing per-chunk page bitmaps provide exact range
availability for both slab and variable children; `SLAB` and `SLOT_RANGE`
descriptors remain the free-routing authority. One 24-byte TLS record holds the
variable cursor and complete candidate FIFO. Small retains its fixed-class slab
table. The Linux entry adapter additionally binds one 24-byte cursor lazily for
each of C40 and one recent-slab return lane; total TLS is 1,432 bytes while the
pointer-free registered owner remains 448 bytes. Small classification is
arithmetic through 512 bytes and one generated 256-byte map thereafter.
Neither fast path enters the page provider. Registered free reuses one
descriptor load; an exact variable frontier rewinds directly. Remote return
remains one release OR, and owner drain alone returns descriptor-defined ranges
to the page maps. Generated claims above 16 MiB remain dedicated single-allocation
containers with exact payload-prefix commitment through the 1-GiB ceiling.
The exact 32-KiB class uses a measured 128-page/512-KiB shape with 16 slots;
all other classes retain the 32-page/128-KiB ceiling. First medium-container
activation best-effort prepares the 64 external bitmap pages that a subsequent
32-KiB phase can select. This moves 192 KiB of metadata residency before the
handoff and removes 48 timed minor faults without changing any repeated
allocation or free path.

The first medium-origin container receives best-effort avoid-huge advice before
payload first touch; later dense and large-origin containers receive
prefer-huge advice. Fixed slabs reserve low page IDs and variable cursors reserve
high page IDs. The selected alternating-phase policy has a 72,244-KiB median
timed RSS for a 64-MiB live peak with zero timed faults after warmup.
Same-direction and
direct-current placement experiments grew RSS to roughly 117 and 154 MiB and
were rejected. Logical page return is therefore complete, while physical
discard remains a separate pressure policy.

Next boundary: run broader application and loader/TLS compatibility workloads
against the now-closed shared-container checkpoint. Do not expand above 1 GiB,
add NUMA policy, or introduce another range representation before those results
show the next production bottleneck.

The page-container reuse chain has an owner-only FIFO tail. The four-byte
field grows the standalone variable handle from 20 to 24 bytes but uses former
structure padding, so the production thread remains 448 bytes. The later class
cursors are adapter-only prepared state and bring allocator TLS to 1,432 bytes.
A deterministic 128-KiB FIFO test proves that
repeated 512-object rounds stay within the first round's containers. In the
corresponding Release workload nalloc records a 14.619-ns/pair median with zero
timed faults, versus jemalloc's 115.778 ns and system/mimalloc at about 1.63 us.
The reverse-phase diagnostic reduces nalloc's medium-warmup RSS from about 904
MiB to 68 MiB. The reciprocal handoff and explicit avoid/prefer VMA policy cut
the eight-round alternating workload from 4,336 to 248 timed faults. The
follow-up dense-small boundary cuts the one-way 16-MiB small phase from 4,241
to 664 faults and from 5,909.604 to 2,381.951 ns/pair, with cleanup RSS flat at
about 21.3 MiB. Its alternating median is 1,078.165 ns/pair, narrowly ahead of
the measured system/mimalloc results while retaining more memory; jemalloc is
still much faster but retains about 85 MiB. The remaining one-way gap is now
payload first-touch/THP behavior rather than per-slab protection changes or
variable-run search.

Same-owner LIFO free rewinds the one shared variable-slot cursor. The registered
route reuses its descriptor load, and the exact nonzero frontier is itself the
current epoch signal. Older local ranges remain queued in owner-only returned-
start bits; a frontier rewind folds at most 16 adjacent descriptor-defined
ranges, and remote writers still perform one release OR. Exhaustion returns
complete ranges to the exact page maps and reserves another bounded cursor.
Non-LIFO, remote/scaling,
mixed-lifetime, RSS, and fault workloads have complete five-repetition Release
results against the system allocator, jemalloc, and mimalloc; TCMalloc was
unavailable. The initial matrix exposed four owner-local batched-small losses.
The selected 21-ID plus contiguous-slot representation and direct registered
descriptor route remove those losses; nalloc has the lowest median in all 22
rows in that steady-state same-host matrix. The newer reciprocal phase row
extends the matrix and retains the losses stated above. Remote 64-byte
allocation/free has an
8.552-ns median with no timed faults or RSS growth. Remote medium and large
lead the best comparison allocator by 4.37x and 8.16x, but some samples still
materialize 60--220 KiB and 128 KiB after warmup. Variable-page remote
working-set stability and application workloads are the next focused
performance gates.

The 2026-09-02 entry-path follow-up closes the two narrow steady-state losses
that remained after per-class cursor preparation. In CPU-pinned GCC Release
runs, 64-byte batch-one is 4.206 ns/pair versus TCMalloc's 6.225, mixed-small
FIFO is 4.965 versus 5.333, and 128-KiB batch-one is 5.755 versus 5.952 over the
longer nine-sample run. The compact map adds 232 net mapped read-only bytes; the
final DSO is 84,172 bytes `.text`, 1,878 `.rodata`, 1,432 `.tbss`, and 1,224
`.bss` with GCC and 89,932/1,856/1,432/1,224 bytes with Clang. This closes only
those synthetic cases. Broader application, thread-
scaling, RSS, and lifetime-distribution gates remain the next boundary.

The distinct small and variable-page fast paths now converge only after
exhaustion. One dispatcher branches to the canonical-class small transition or
selects the medium/large target before their shared variable-slot transition.
The duplicate general allocator transition and size-remapping small refill APIs
are removed. GNU/Clang Release section granularity plus Linux DSO dead-section
removal reduces GCC `.text` from 92,636 to 67,132 bytes and Clang from 98,860 to
70,668 without changing hot public symbol sizes, TLS, BSS, metadata, or
synchronization. The static core retains independently used lifecycle,
reclamation, diagnostic, and reference mechanisms. See
[implementation/allocator.md](implementation/allocator.md).

The follow-up instruction trim makes class-or-page route formation a one-time
transition operation. The public mapper accepts zero as class zero, deferring
its one-byte normalization until a true refill; GCC's 64-byte allocation hit is
one instruction shorter and Clang is unchanged. Canonical slow routes are not
revalidated. Relative to the preceding commit, GCC/Clang DSO `.text` falls a
further 224/160 bytes with no metadata, TLS, BSS, synchronization, VM, or
payload-access change. See [implementation/allocator.md](implementation/allocator.md).

Consumable-slot exhaustion now enters one out-of-line bitmap transition without a
caller-side preview of the same backing summary. The sole transition check
either publishes a contiguous sequence, extracts up to 21 fragmented slot IDs,
or transfers to remote drain/slab selection.
The public hit is unchanged; GCC/Clang shrink the transition by 32/8 bytes, and
a focused 2-KiB FIFO counter A/B retires fewer instructions and branches despite
the additional call at true local exhaustion. See
[implementation/allocator.md](implementation/allocator.md).

The production aligned-allocation APIs now validate their distinct ABI rules
once and share one trusted allocation/return boundary. A direct address-or-zero
result avoids status/output stack traffic; the discarded form was measurably
worse. GCC/Clang Release DSO `.text` falls another 256/416 bytes, aligned
allocation/free retires about six fewer instructions, and POSIX allocation/free
is instruction-neutral. Reusable explicit-context validation remains intact;
tests and benchmarks now use production-API rather than preload terminology.
See [implementation/allocator.md](implementation/allocator.md).

Closed internal result paths now carry only fields that can vary. Candidate
selection returns one outcome, exact mechanism prefixes copy directly, fixed
enum offsets use asserted arithmetic, and three irregular cold mappings use 28
bytes of read-only tables. Relative to `1bb3629`, GCC/Clang Release DSO `.text`
falls 448/864 bytes; linked read-only data grows 24/32 bytes, for net mapped
text-plus-table reductions of 424/832 bytes. Generic `*_result_make` helpers
are gone; selectively retained two-byte packing points have measured Clang text
benefit and emit no symbol or call. Public malloc/free assembly, TLS,
BSS, mutable metadata, synchronization, VM, and payload-access behavior are
unchanged. Focused refill counters improve except for an upper-small remote
drain trade of one instruction for three fewer branches. Forced outlining and
global/selective IPO were rejected for measured transition or batch-throughput
regressions. See [implementation/allocator.md](implementation/allocator.md).

Implementation status: Phases 0 through 4 are complete.
Phase 0A has initial
fixed-geometry, size-class/slab-shape, bitmap/remote-return, reciprocal
slot-index, and Linux discard/refault results; cross-platform runtime probes
remain. Phase 1 is complete: checked arithmetic, strong compact IDs, geometry
profiles, and the allocator-agnostic dense shadow mapper plus the generated
eight-byte descriptor encoding, production local/remote bitmap primitives, and
generated C40 size-class/slab-shape mechanism were completed on 2026-08-24.
Phase 2 VM, guarded geometry-bootstrap, within-chunk page/run work, an exact
hierarchical directory, and a caller-selected transactional page-pool shard are
implemented. The directory and locked shard are retained reference mechanisms,
not the production synchronization design. The 256-chunk atomic claim group and
eight-byte per-chunk lifecycle/owner-generation word, standalone eight-byte
skip-don't-wait metadata commit-unit lifecycle, guarded lifecycle and
two-level commit-state mappings, and failure-atomic VM transaction are
implemented. The bounded top-level advisory claim directory and eight-chunk
owner-local page arena now connect guarded metadata acquisition, `OWNED`
publication, atomic-free local page/run operations, rollback/quarantine, and
empty retirement. External slab/run descriptor spans now publish and retire
over those logical reservations with failure rollback and descriptor-gated
chunk retirement. The standalone 32-byte run-head lifecycle, cache-line-isolated
owner registry, publication leases, versioned returned-run head, 4,096-bit
node-local abandoned-domain set, and cache-line owned-chunk manifest are now
implemented. The stable-domain transaction now integrates quiescent manifest
publication, abandoned discovery, root-first committed-metadata preflight,
exact arena validation, rollback signaling, and registry reactivation. Bounded
two-pass returned-run reconciliation now clears descriptors, restores owner-
local page bits, and quarantines only a corrupt detached domain. Guarded
native-page range-shadow commitment and its production arithmetic resolver are
now implemented without increasing the eagerly committed root. Guarded
owned-chunk manifest commitment and production recovery resolution are also
implemented. The owner registry now has a separate guarded lazy plane with
arithmetic slot/token routing; production slot allocation and nonzero-range
abandoned discovery now have a compact lock-free mechanism. Guarded node
ownership and preparation of accessible registry pages are now connected by a
guarded production node pool with failure cleanup. Production owner-domain
registration and nonblocking final slot reuse remove the last fixture boundary
before Phase 3. Phase 3 now has guarded local/remote slab-record mapping and an
owner-local slab lifecycle for every generated C40 class. Its 336-byte
`nalloc_small_slabs` record, slab reuse, transactional refill, known-empty
retirement, derived full/dense/sparse/empty categories, complete
transition-maintained circular reuse queues, density reorder,
direct cold unlink, and randomized density model are implemented. The explicit-context
small-runtime engine now composes those slabs with the owner domain, bounded
chunk refill, generic local-free routing, and
complete close in a then-exact 432-byte owner-thread state. The retired
fixed-slot large table temporarily grew that historical state to 736
bytes; the current unified variable-slot composition is 448 bytes. Normal-signature C
allocation symbols, implicit process bootstrap, and TLS placement were
deliberately deferred to Phase 7 so validation executables could not interpose
themselves; the constrained Phase 7 target remains isolated below.
The first Phase 4 checkpoint now routes cross-owner slab frees through the
immutable descriptor to one release RMW in the isolated remote bitmap. The
owner acquire-drains `slab[class]` only after local exhaustion, and final
close drains every described slab. Four-thread integrated fan-in, the existing
OR/exchange race model, Release assembly, and footprint evidence are recorded.
Bounded owner-side polling now discovers older full slabs during continued
allocation without changing remote free. Stable-domain thread abandonment and
range-aware reaper adoption now drain external remote records, reabandon live
slabs without allocating from them, retire only exact-empty slabs/chunks, and
retain resumable close state around paused publishers. Protected-page tests and
ten optimized discard/residency runs now prove that remote return, owner drain,
and reaping do not access or re-resident cold C39 payload pages. The current
WSL2 AArch64 PMU exposes no HITM/cache-to-cache event; that counter remains a
portability rerun on capable hardware rather than a proxy measurement. The
first Phase 5 checkpoint now composes owner-local page-range reservation, guarded
run-head preparation, payload commitment, descriptor-last publication, exact
local retirement, registry remote return, and bounded owner drain in an
explicit-context medium engine. It supports native-page-aligned 2..512-page
runs within one chunk and shares the existing stable domain with the small
engine without adding thread state. Protected-payload, VM failure, corruption,
remote-return, and full-chunk reuse tests cover the boundary. Dense descriptors
now distinguish fresh, retained, live committed/zeroed, and terminally
quarantined payload pages without another shadow region. Slab and medium
retirement publish retained state, retained reuse skips payload commit, and
uncertain VM work keeps exact logical ownership. Medium-aware abandoned-owner
reaping now classifies `LIVE`, `RETURNING`, and `RETURNED` run heads, drains
exact returned snapshots, republishes domains with live runs, and closes them
after final return without accessing payload. Generated regime/alignment
routing now selects the 32-KiB small boundary and carries both large-cutover
candidates. A generated 25-record extent-class table and reusable lock-free
whole-slot claim mechanism now map 256-KiB..1-GiB size/alignment classes and
claim one complete chunk-rounded extent with one bit. The final one-eighth of
each 4-KiB geometry profile is now immutably divided among those extent classes and
excluded from ordinary node-pool claims. Extent heads, descriptors, and
VM composition now join in a 24-byte explicit-context runtime. It commits only
growth above an exact retained prefix, publishes descriptors/head last, applies
complete-subrange huge-page preference once per physical-prefix growth, and
performs metadata-only free from any thread. A 32-byte immutable allocation
runtime now composes the generated policy with all three regime contexts. Its
trusted hot entry maps once and inlines small-slabs allocation; arithmetic free
dispatch and validating usable-size lookup access only external metadata. Validating
multiplication/zeroing and metadata-derived `realloc` now provide retained-zero,
in-capacity, moving-content, and failure-preservation semantics without headers.
Distinct C/POSIX aligned rules now share that routing without headers. Requests
above 1 GiB and large-extent in-place growth remain deliberate constraints;
normal-signature C symbols, implicit process bootstrap, and TLS have now entered
the constrained Phase 7 checkpoint described below.
Same-owner medium realloc uses a versioned external shape transaction to
exact-claim or return an adjacent owner-local suffix without payload
bookkeeping or metadata growth. Exact owner and extent statistics now
derive live, remote-pending, retained, committed, quarantined, and unresolved
state without persistent counters or payload access.
Phase 6 now has its first physical-reclamation mechanism: an owner-exclusive
exact retained-run transaction claims 1--512 ordinary pages before one batched
decommit, publishes fresh descriptors before restoring availability, and
quarantines the retained claim on uncertain VM failure. No normal allocation,
free, or remote-return path changes. A compact caller-owned policy now performs
one bounded, quiescent owner scan, prefers whole retained chunks, and invokes at
most eight exact transactions over at most 4,096 pages. It adds no persistent
metadata or default automatic reclamation threshold.
The explicit allocation runtime now provides a validating quiescent-owner hook
over that policy. The requested registered-owner boundary additionally walks
only its complete page-container chain, drains external slab returns, and
retires proved-empty slabs before observing or reclaiming ordinary pages.
Shared-extent physical reclamation and scheduling remain separate mechanisms.
Initial real-runtime workloads now compare immediate retained and reclaimed
reuse for one whole 2-MiB chunk and for 448 holes around a 256-KiB survivor.
Whole reclaim refills with one huge-page fault; sparse reclaim saves 1.75 MiB
but refills with 448 base-page faults and no immediate huge collapse.
Delay and phase-churn profiles now show unchanged physical state through one
second without pressure, repeat those refault counts for eight consecutive
reclamation cycles, and observe eventual sparse-refill THP collapse after 30
seconds on the measured host.
The full eight-chunk owner workload now validates exact 0..16-MiB retained
ceilings in whole-chunk steps: every retained chunk preserves 2 MiB of RSS and
huge backing and saves one immediate refill fault.
Targeted pageout now measures safe mapping-scoped kernel reclamation: lazy pages
become fresh-zero/refault state, retained-dirty pages preserve content but still
fault, and retained THP backing is not immediately recovered. The aggregate
node-budget planner is implemented as two allocation-free linear passes over
caller-owned eight-byte records, without persistent metadata. Shared
medium/large empty containers now have their separate exact inverse
transaction: it claims one `AVAILABLE` extent, decommits its retained prefix,
and publishes fresh external state or terminal quarantine without touching
payload or changing malloc/free. Aggregate shared-extent selection and the
generation-tagged lock-free node request/report transport are also implemented.
Planner/transport/owner/shared composition and bounded scheduling are now
implemented without persistent coordinator state. Checked single-node process
composition and non-waiting manual invocation are also implemented. Owner-cache
retirement is ordered before owner reporting; multi-node publication, defaults,
and pressure policy remain.

This turns [the architecture](architecture.md) into independently testable
increments. A phase completes only when its artifacts and gates are met. Later
agents should not implement across phase boundaries unless a small experiment
is explicitly needed to settle a listed decision.

## 1. Rules for every phase

1. Never place allocator state/pointers in payload, including freed slots.
2. Add mechanism tests and primitive benchmarks with the mechanism.
3. Keep slow paths out of line; inspect hot assembly before accepting an
   abstraction.
4. Put policy constants in generated/configuration data, not scattered literals.
5. Keep C mechanisms allocation-free and independent of public malloc.
6. Do not add an atomic, counter, or cache-line write to a local fast path
   without benchmark evidence and an architecture update.
7. Measure resident metadata and `.text`, not only throughput.
8. Prefer compact IDs/bitmaps over pointers/linked structures.
9. Run format, tidy, unit, appropriate sanitizer, and benchmark smoke gates.
10. Update decisions and baselines with architectural changes.
11. Production allocation, free, page acquisition, ownership transfer, and
    reclamation never wait for another allocator thread to release a lock.
    VM calls may block and are reported separately.
12. A state owned by another thread is skipped, not polled. Stalled-thread
    injection is required for every new shared lifecycle.
13. Structure every repeated production path as prepare, consume, transition:
    validate and publish a complete epoch once, consume it with direct
    bounded operations, and enter an out-of-line transition only on an explicit
    exhaustion/lifecycle signal. Shared mutation requires an acquired/versioned
    snapshot or atomic claim rather than an owner-only epoch.

## 2. Phase 0: project and measurement foundation

### Deliverables

- CMake 3.24+ project with C17/C++17, extensions disabled.
- Adapted `~/projects/latte/cmake` format, tidy, sanitizer, and target-scoped
  quality modules.
- Presets: `dev`, `sanitize`, `tsan`, `benchmark`, `tidy`.
- Latte's LLVM/two-space/80-column `.clang-format` initially.
- C and C++ clang-tidy setup with documented low-level exceptions.
- Pinned GoogleTest and Google Benchmark through `FetchContent`, with
  system-package/offline options.
- Empty-but-running unit and benchmark executables registered with CTest/CMake.
- Environment recording for compiler, CPU, OS, page size, and flags.
- Binary section-size report and assembly generation targets.

### Build boundaries

- `nalloc_project_options_c`: warnings, visibility, C17, no extensions.
- `nalloc_project_options_cxx`: C++17, no RTTI/exceptions for owned mechanisms.
- `nalloc_cxx_throw_options`: exceptions enabled only for throwing new adapter.
- `nalloc_test_support`: GoogleTest helpers, production-independent.
- `nalloc_benchmark_support`: Google Benchmark/report helpers, production-
  independent.

Never impose `-fno-exceptions`/`-fno-rtti` globally on consumers. Adapt Latte's
tidy module to set both `C_CLANG_TIDY` and `CXX_CLANG_TIDY`.

### Gates

- Every preset configures cleanly.
- dev build/CTest, `format`, and `check` work without source globbing.
- Disabling tests/benchmarks avoids fetching their dependencies.
- A build test proves exception adapter options are isolated from the core.

## 3. Phase 0A: architecture assumption probes

Small standalone experiments, not allocator implementation:

1. Reserve aligned 16 TiB, 4 TiB, and 1 TiB payload plus proposed shadows on
   Linux/Windows; do not touch them.
2. Measure initialization, VMA/region count, sanitizer/ASLR collisions, and
   fallback handling.
3. Compile/benchmark arithmetic shadow lookup and ID conversions on
   Clang/GCC/MSVC; inspect instructions.
4. Generate 40/44/48 class candidates; compare waste, slab tail, mapping cycles,
   branches, table bytes, and `.text`.
5. Search shapes under 256 slots and one chunk. Use a 128-KiB candidate maximum
   normally; the measured exact 32-KiB exception may use 512 KiB. Report
   resident metadata by workload distribution.
6. Benchmark one-to-four-word local bitmaps and remote atomics, including many
   producers on one word.
7. Validate reciprocal slot division and exact-boundary checks. The initial
   [reciprocal experiment](experiments/reciprocals.md) selects one Q32
   multiplier and correction-free multiply-high under the generated slab
   bounds.
8. Probe `MADV_FREE`, `MADV_DONTNEED`, Windows reset/decommit, THP, and refault
   behavior without embedding policy. The initial
   [discard experiment](experiments/discard.md) measures Linux base/huge-page
   behavior and compile-checks the Windows mechanisms; Windows runtime and
   pressure-driven lazy reclamation remain open.

Write focused reports under `docs/experiments/`, with machine-readable results
retained as artifacts. Freeze only initial profile order, descriptor layout,
class/shape table, control-record size, and initial small threshold.

### Gates

- Target Linux supports one practical fixed geometry without eager RSS/commit.
- Descriptor lookup has no data-dependent tree/hash access.
- Mapper is bounded/tested for every size through its limit.
- Selected records meet a recorded metadata-per-live-MiB budget.

If G16 is unreliable, choose G4/G1; do not hide failure with a general mapping.

## 4. Phase 1: base and geometry mechanisms

Progress: the base/ID/geometry/shadow package is recorded in
[implementation/geometry.md](implementation/geometry.md), and the descriptor
package in [implementation/descriptor.md](implementation/descriptor.md). The
bitmap package is recorded in
[implementation/bitmap.md](implementation/bitmap.md), and the generated C40
mechanism in [implementation/size-class.md](implementation/size-class.md).
Phase 1 is complete.

### Deliverables

- Fixed types, checked arithmetic, bit/alignment helpers, attributes, cache/page
  constants.
- Strong page/chunk/owner IDs and sentinels.
- Geometry profiles and address/page/chunk conversions.
- Allocator-agnostic dense mapper parameterized by bases, shift, descriptor
  size, and bounds.
- Generated 8-byte descriptor encoding and assertions.
- C11 atomic/non-atomic bitmap operations.
- Generated size-class table and mapper.

### Tests and Google Benchmarks

- Exhaustive boundary encoding/geometry and random property tests.
- Every size/alignment boundary and table invariant.
- Every valid bitmap word count/mask.
- Shadow dependency chains, ID conversion, mapper alternatives, local bitmap,
  remote set/drain.

### Gates

- No libc allocation in production mechanisms.
- `sizeof(page_descriptor) == 8` and masks are verified.
- Hot helpers have reviewed compact Clang/GCC assembly.
- Benchmark and `.text` reference summaries are recorded.

## 5. Phase 2: VM and page-range mechanisms

Progress: the injected VM contract, Linux/Windows lifecycle backends, and
transactional thirteen-region guarded geometry bootstrap are implemented and
recorded in [implementation/vm.md](implementation/vm.md) and
[implementation/geometry-bootstrap.md](implementation/geometry-bootstrap.md).
The independently modeled chunk leaf/summary bitmap and within-chunk run search
are recorded in [implementation/page-bitmap.md](implementation/page-bitmap.md).
The pointer-free 256-chunk hierarchical directory is recorded in
[implementation/chunk-directory.md](implementation/chunk-directory.md). Its
caller-selected transactional shard and VM integration are recorded in
[implementation/page-pool.md](implementation/page-pool.md). The locked shard
demonstrated transaction and density behavior but is now a reference oracle:
its TTAS lock violates the production progress contract. Atomic chunk claiming
is implemented at the 256-chunk leaf-group level and recorded in
[implementation/chunk-claim.md](implementation/chunk-claim.md). The dense
lock-free lifecycle/owner-generation word is recorded in
[implementation/chunk-lifecycle.md](implementation/chunk-lifecycle.md).
The independently reusable skip-don't-wait commit-unit lifecycle is recorded in
[implementation/metadata-commit.md](implementation/metadata-commit.md). Its
two-level lazy commit hierarchy and VM transaction are recorded in
[implementation/metadata-plane.md](implementation/metadata-plane.md).
Top-level group selection and the owner-local arena are recorded in
[implementation/page-arena.md](implementation/page-arena.md). External
descriptor publication/retirement is recorded in
[implementation/descriptor-publication.md](implementation/descriptor-publication.md).
Standalone run-head state is recorded in
[implementation/run-head.md](implementation/run-head.md). The cache-line
isolated owner registry, stable compact tokens, publication leases, and
versioned returned-run MPSC head are recorded in
[implementation/owner-registry.md](implementation/owner-registry.md). Bounded,
level-triggered abandoned-domain discovery is recorded in
[implementation/abandoned-set.md](implementation/abandoned-set.md). Compact
arena serialization is recorded in
[implementation/owned-chunk-manifest.md](implementation/owned-chunk-manifest.md).
Stable-domain handoff and rejection rollback are recorded in
[implementation/owner-recovery.md](implementation/owner-recovery.md). Detached
medium-run reconciliation and its terminal failure boundary are recorded in
[implementation/returned-run.md](implementation/returned-run.md). Three-level
guarded run-shadow commitment and production resolution are recorded in
[implementation/run-plane.md](implementation/run-plane.md). Two-level guarded
manifest commitment and production recovery resolution are recorded in
[implementation/manifest-plane.md](implementation/manifest-plane.md).
Two-level guarded owner-registry commitment and arithmetic token routing are
recorded in [implementation/registry-plane.md](implementation/registry-plane.md).
The lock-free registry range bitmap and nonzero-range abandoned discovery are
recorded in
[implementation/registry-slot-pool.md](implementation/registry-slot-pool.md).
The compact node-backed owner registration and final-close transaction are
recorded in [implementation/owner-domain.md](implementation/owner-domain.md).

### Deliverables

- Injected platform-neutral VM interface.
- POSIX/Linux reserve/commit/discard/protect backend.
- Windows backend or compile-complete stub if Linux is first; calls do not leak
  upward.
- Guarded geometry bootstrap and fallback profiles.
- Chunk leaf/summary page bitmap.
- Run search with prefix/suffix/longest metadata.
- Reference hierarchical chunk directory and transactional locked shard.
- Atomic per-node available-chunk leaves with optional advisory summaries.
- Lock-free chunk lifecycle publication and runtime atomic-capability gate.
- Owner-local page arena that allocates page ranges from exclusively owned chunks.
- Skip-don't-wait metadata commit-unit lifecycle and failed-claim rollback.
- Arithmetic lifecycle/commit-state/root mapping and guarded lazy VM
  transaction.
- Idempotent same-range commit capability or quarantine of an uncertain
  abandoned commit unit.
- External descriptor publication/retirement.
- Standalone external run-head record, owner-registry returned-run queue,
  node-local abandoned-domain set, compact owned-chunk manifest, and stable-
  domain recovery transaction with returned-run reconciliation; guarded run-
  record, manifest, and registry commitment are integrated.
- Guarded production node pool plus compact owner-domain registration and
  nonblocking final close/slot reuse.
- VM failure injection.

### Verification

- Fake-backend state machine and rollback tests.
- Random page/run operations against independent bit-vector model.
- Split/coalesce/cross-word tests.
- Decommit/recommit with descriptor retention.
- Real lazy-allocation/guard smoke tests.
- Page/run search, chunk claim/return, VM refault, and pool scaling benchmarks.
- Stalled-thread injection after claim, commit ownership, publication,
  retirement, and abandonment transitions; unrelated threads must complete.
- Claim-summary race tests including stale positive repair and a fallback that
  prevents stale-negative starvation.

### Gates

- Geometry reservation does not materially grow RSS.
- Existing chunks fill before new ones open.
- No pointer-linked lookup/allocation tree.
- Memory lifecycle counters reconcile exactly.
- No production mutex, spinlock, or seqlock-mediated exclusion.
- All atomics required by the advertised configuration report lock-free.
- Owner-local page allocation and return use no atomic operation.
- A paused owner can strand only its bounded owned capacity; it cannot prevent
  another thread from claiming other available chunks.
- Metadata initialization or reclamation is never waited upon by another
  allocator thread. OS calls remain outside the nonblocking guarantee.
- Recovery never repeats an uncertain VM transition unless the backend contract
  and platform/fake-backend tests establish that transition is idempotent.

## 6. Phase 3: single-thread small allocator

### Deliverables

- Generated slab-shape table and direct owner-local shadow.
- Thread state with owner token, one `slab[class]` reference, one circular
  reuse-queue tail per class, and a C40 reorder word. The 336-byte
  `nalloc_small_slabs` record is first in the exact 448-byte pointer-free
  owner-thread state.
  Forty-one biased
  slab references make zero-filled TLS and the non-small sentinel exhausted
  without a lifecycle branch on the attempted consume path.
- Slab create/publish, local allocate/free, refill, and
  empty reuse are implemented.
- Owner-local dense/full/sparse/empty categories, complete circular compact-ID
  reuse queues, density reorder, and direct retirement unlink are
  implemented without
  per-slab category fields or allocation-policy reconstruction scans.
- Explicit-context small allocation/free engine; unsupported regimes fail
  clearly. Normal-signature prefixed symbols and TLS bootstrap remain Phase 7.
- Cold/noinline slow paths.

### Verification

- Every class fills/exhausts/frees/reuses in permutations.
- Alignment, slot arithmetic, routing, tail-mask tests.
- Random single-thread model stress.
- Density mechanism tests without freezing thresholds.
- Fixed/random small benchmarks, class boundaries, exhaustion/selection,
  metadata RSS, hot `.text`, and assembly.

### Gates

- Local slab allocation/free contain no atomic, lock, global write, or payload
  bookkeeping access.
- The TLS object uses the implemented layout directly: the 164-byte biased
  slab-reference array remains first, followed by the 160-byte reuse-tail array,
  eight-byte reorder word, 24-byte variable-page state, 80-byte owner domain,
  and bounded claim/lifecycle tail.
- No per-object pointer cache.
- Fast-path code fits the Phase 0A budget.

## 7. Phase 4: remote free and thread lifecycle

Progress: cache-line-isolated multiword remote records, one-release-RMW routing,
validating duplicate/overlap diagnostics, exhaustion-triggered acquire drain, and
bounded final-close drain are implemented in
[implementation/small-slab-remote.md](implementation/small-slab-remote.md).
The implementation adds no metadata bytes and preserves the local fast path.
Exact one-RMW-preserving discovery for older full slabs is implemented in
[implementation/remote-polling.md](implementation/remote-polling.md).
Stable-owner, empty-only abandoned slab reclamation is implemented in
[implementation/abandoned-slab.md](implementation/abandoned-slab.md). All
mechanism deliverables are complete. Cold-payload residency/page-fault evidence
and the current host's cache-counter capability boundary are recorded in
[implementation/cold-payload.md](implementation/cold-payload.md). HITM or an
equivalent cache-to-cache event remains a portability rerun where supported.

### Deliverables

- Cache-line-isolated atomic remote shadow.
- One-release-fetch-or remote free and acquire-exchange drain.
- Multiword masks and debug overlap checks.
- Immutable owner routing.
- Thread registration/teardown, abandoned set/reaper.
- Stable-owner/empty-only transfer primitive.
- Optional debug duplicate diagnostics without release cost.

### Correctness before optimization

- Reference one-slab state machine.
- Exhaustive one/two-slot set/drain schedules.
- Owner-exit model concurrent with remote frees.
- Written C memory-model happens-before argument.

### Stress/benchmarks

- 1:N/N:1 producer-consumer, ring handoff, fan-in/out.
- Owner exit with in-flight remote traffic.
- One-hot-word contention versus distributed slots.
- Local allocation while peers remote-free the slab.
- HITM/invalidations on local versus remote lines.
- Cold-payload free/residency test.

### Gates

- No return is lost/reused twice under model/stress.
- Remote free normally has one atomic RMW and no payload access.
- Remote activity does not read/write owner-local hot state.
- Concurrent remote traffic stays within a recorded local-throughput budget.
- Final remote free eventually enables abandoned slab reclamation.

## 8. Phase 5: complete regimes and C semantics

### Deliverables

- Medium owner-local page-range allocation/free. The explicit-context,
  native-page-aligned 2..512-page checkpoint, retained commit state, and
  abandoned-owner composition and three-regime internal dispatch are
  implemented; normal-signature public dispatch remains.
- Size-segregated fixed-geometry extent classes with one-bit atomic claim
  per complete extent; no piecemeal multiword reservation. The generated table,
  arithmetic anchor mapping, and 256-extent lock-free leaf group are
  implemented. The generated fixed partition, compact route/group config, and
  ordinary-pool boundary are also implemented. A guarded external metadata pool
  now materializes every generated group behind a page-separated immutable
  directory. A pointer-free 32-byte extent head now provides lock-free shared
  claim/retirement and retained physical-prefix state. Its shared-shadow
  lazy plane and cross-chunk descriptors are implemented through 262,144 pages;
  a 24-byte explicit-context runtime now composes suffix-only payload commit,
  descriptor/head publication, retained logical free, huge-page advice, and
  exact extent release.
- Experimental regime thresholds. The 4-KiB profile now selects the measured
  1-MiB medium ceiling while retaining the 256-KiB candidate for comparison.
- `calloc` and `realloc` are implemented at the explicit-context boundary with
  validating and trusted registered-thread variants; normal signatures remain.
  `aligned_alloc` and `posix_memalign` now apply their distinct size/alignment
  validity rules over the same boundary; normal signatures/errno mapping remain.
- External fresh-zero tracking is implemented for slab, medium, and large
  physical lifetimes. Same-owner medium in-place grow/shrink is implemented;
  large extent resize remains deferred.
- Prefixed usable-size/statistics test APIs. Metadata-only usable size is
  implemented for exact slab, medium, and large bases. Exact quiescent
  owner/extent snapshots derive state from existing metadata without
  allocation/free counters; RSS and pressure telemetry remain Phase 6.

### Verification

- Overflow, zero-size, alignment and realloc conformance.
- All descriptor transitions and mixed-regime content model stress.
- Large alignment without headers.
- Extent-class size/alignment boundaries, claim contention, exhaustion, and
  internal/virtual-space fragmentation.
- VM failure at each step.
- Size/threshold sweeps, aligned/realloc, mixed realistic distributions,
  burst/idle/refault benchmarks.

### Gates

- No API needs an allocation prefix/suffix header.
- Every valid free maps arithmetically.
- Thresholds have comparison data.

### Current checkpoint

The implemented medium mechanism is deliberately narrower than Phase 5's
complete regime. It proves descriptor-last allocation, exact arithmetic free,
metadata-only remote publication and drain, full-chunk reuse, and terminal
cleanup ownership after corrupt return or uncertain VM work. The dense
descriptor now owns fresh/retained/quarantined physical state at zero added
metadata bytes. Slab and medium allocation capture that state only after
logical reservation; retained reuse skips the OS call, while fresh/mixed reuse
commits before publication. Medium descriptors now participate in
abandoned-domain reaping. Generated routing selects the measured 32-KiB small
boundary, proves compatible C40 alignment through one 4-KiB page, and retains
explicit 256-KiB/1-MiB medium candidates. Generated extent-class records now
cover 25 candidates from 256 KiB through 1 GiB, and one cache-line group
atomically claims up to 256 complete extents using the same authoritative-leaf/
advisory-summary mechanism as chunk claiming. The final one-eighth of every
4-KiB geometry profile is now divided into immutable stride-aligned extent class spans;
compact arithmetic routes reconstruct extent class/group/extent IDs, and node-pool
bootstrap cannot cross the ordinary prefix. A separately mapped guarded pool
now eagerly commits the fixed 12--100-KiB metadata working set and materializes
all profile groups. Its immutable 25-extent class directory occupies its own page;
every shared atomic group occupies an independent cache line. Circular claim
selection is lock-free, scans at most 11/41/164 groups for G1/G4/G16, and never
accesses payload. The separately testable extent head now distinguishes logical
lifetime from a retained committed prefix. Any freeing thread may claim
`LIVE -> RETIRING` without an owner queue; exact rollback republishes
`AVAILABLE`, while uncertain work quarantines the generation and keeps its
extent claimed. Its 32-byte stride is compatible with the existing page-indexed
allocation-head shadow, and extent/ordinary metadata pages cannot mix at the
chunk-aligned boundary. The extent-only lazy adapter now enforces that type
boundary and reuses the existing three-level commit hierarchy. Cross-chunk
descriptor preparation is bounded by 512 metadata pages; complete-range
validation precedes publication or retirement, including at the 1-GiB ceiling.
The explicit-context runtime now connects those mechanisms. Payload commit
touches only growth above the head's exact retained high-water mark; uncertain
commit quarantines the head and descriptor range while retaining the extent.
Free from any thread rejects interior pointers before `RETIRING`, retires all
descriptors, release-publishes the extent, and preserves committed/huge-page
physical facts without a VM call or payload access. Complete huge-aligned
subranges are advised only after commitment and not again until the prefix
grows. Mixed-phase and sparse-survivor Release benchmarks now select the 1-MiB
medium ceiling: it reuses one owner-local chunk where the 256-KiB candidate
retains five size-segregated slots, reducing measured resident pages from 736
to 256/320 and improving both GCC and Clang lifecycle time. Shared-group claim
contention still scales poorly at one deliberately shared line, so public
cursor policy must distribute groups. Both generated records remain available
for experiments, but the generated default is frozen. See
[implementation/page-slot.md](implementation/page-slot.md). The new
immutable 32-byte allocation runtime supplies that distribution policy from the
stable owner token and composes all three mechanisms. Small active hits map
once and remain inline; free uses one arithmetic descriptor load before regime
dispatch. Checked zero/alignment semantics, all-boundary integration tests,
cross-thread return, and page-rounded metadata-only usable size are covered.
Calloc now checks multiplication, uses only just-published external fresh-zero
state to skip a medium/large clear, and conservatively clears slab/retained
storage. Realloc reuses class/page capacity without payload access, otherwise
allocates before copying and preserves the old object/output if replacement
allocation fails. One noinline registered allocator prevents the semantic
wrappers from cloning generic dispatch while preserving the header inline for
later C++ fixed-class paths. Release medians and assembly cover retained
zeroing, in-capacity lookup, and moving resize. C/POSIX aligned wrappers now
enforce different size/alignment rules, leave output unchanged on failure, and
route exact alignments through every regime without payload metadata. Their
trusted AArch64 paths use bit tests and a tail branch into registered allocation.
At the aligned checkpoint the runtime object was 3,964/4,132 bytes of GCC/Clang
executable sections and that slice added 416/396 bytes. Medium-resize dispatch
now raises it to 4,212/4,468 bytes, a further 248/336 bytes with no metadata
growth. See [implementation/allocation-runtime.md](implementation/allocation-runtime.md).

Owner-local medium resize now reuses the run head's transient `INITIALIZING`
state to exclude return publication while an exact adjacent suffix is claimed
or released. Growth commits only non-retained suffix pages; shrink retires the
suffix to `RETAINED` before returning bitmap bits. Complete descriptor
preflight precedes mutation, busy adjacency leaves the old allocation intact
for move fallback, and uncertain commit state quarantines only the exact suffix
while restoring the old run. The operation is bounded by one 512-page chunk,
adds no metadata, and leaves ordinary allocation/free unchanged. Retained
grow+shrink pairs measure 214--557 ns with GCC and 228--584 ns with Clang over
9-to-256-page samples. See
[implementation/medium-runtime.md](implementation/medium-runtime.md).

The preload comparison establishes that the ordinary-chunk medium transition
cannot be the repeated public path: mixed FIFO measured about 1,772 ns/pair
against about 399 ns/pair for jemalloc. Medium and large policy routes now use
the same then-20-byte variable-page active/candidate state, returned-start segments,
descriptor resolver, and container reclamation. The most-recent same-owner free
rewinds the shared cursor; older local ranges set owner-only returned starts;
remote free is one release OR without payload access. Transition inspects at
most four inactive containers. A miss rotates the inspected prefix behind one
uninspected candidate, fixing the prior static bounded-prefix starvation without
increasing the scan budget or metadata.

Container target is explicit policy input rather than a second mechanism. At
this historical checkpoint the default medium route requested a 1 MiB
container and the large route retained its
16 MiB target. Short Release diagnostics measured roughly 73 ns/pair for mixed
medium FIFO and 387 ns/pair for the mixed-lifetime run shape at the 1 MiB target;
the latter retained about 10.8 MiB for 4 MiB live. A 16 MiB target was faster
but retained about 51 MiB, and a 512 KiB target was not robust under the current
bounded candidate policy. These battery-powered WSL2 results select the current
checkpoint but are not stable allocator-wide rankings. See
[implementation/slab.md](implementation/slab.md),
[implementation/medium-slots.md](implementation/medium-slots.md), and the raw
`2026-08-29-variable-slot-*` records.

The retired `medium_runtime.c`, its eight-byte TLS cursor, owner-isolated chunk
policy, deallocation resolver, reconciliation, focused tests, and benchmark
entry points are removed. `nalloc_thread` consequently shrinks from 456 to 448
bytes, allocator TLS from 480 to 472 bytes, the immutable allocation composition
from four pointers to three, and the process composition from 1,024 to 960
bytes. Exact optimized `.text` deltas and hot assembly are acceptance evidence
for this slice rather than inferred from the source deletion.

The optimized GCC shared object records 91,100 `.text` bytes, 472 `.tbss`
bytes, and 1,160 `.bss` bytes, versus 97,244/480/1,224 immediately before the
consolidation. Public `malloc` shrinks from 660 to 468 bytes and has no
medium/large branch before its shared page-slot attempt; `free` remains 164 bytes.
The bounded three-repetition Release diagnostic records medium mixed-FIFO,
mixed-lifetime, and 2-MiB/batch-4 medians of 72.585, 254.206, and 57.421
ns/pair, respectively. See
[`2026-08-29-unified-variable-slot-current-wsl2-aarch64.txt`](../benchmark-results/2026-08-29-unified-variable-slot-current-wsl2-aarch64.txt).

Bounded returned-range reuse is now implemented without growing the 64-byte
container-policy record or any TLS/global metadata. Six compact ranges are
coalesced and best-fit selected only at cursor exhaustion; overflow retains the
largest tracked ranges and complete empty recovery remains exact. A focused
five-repetition Release comparison reduces the mixed-lifetime nalloc RSS delta
from 9,484 to 5,468 KiB for 3,968 KiB live (-42.3%) while recording a 241.766
ns/pair median versus jemalloc's 375.845. The optimized DSO adds 960 `.text`
bytes and leaves public `malloc`, `free`, `.tbss`, and `.bss` unchanged. See
[`2026-08-29-returned-range-failure-atomic-final-wsl2-aarch64.txt`](../benchmark-results/2026-08-29-returned-range-failure-atomic-final-wsl2-aarch64.txt).

The current measured policy uses one 2-MiB medium geometry, explicitly applies
best-effort avoid-huge advice to the first container, and applies prefer-huge
advice to later containers after exhaustion proves sustained demand. A first
page-container transition also
uses the existing owner-maintenance and retention mechanisms to decommit only
complete empty 2-MiB small chunks. It adds no state, fast-path instruction,
atomic, or payload access. In 11 small-to-medium phase repetitions nalloc has a
7.877-us/pair median, 681 minor faults, and 68,384-KiB peak RSS, beating the
best available comparison on both median time and peak RSS. Post-free medium
retention remains about 68.4 MiB and is still an open scheduling problem. See
[implementation/page-slot.md](implementation/page-slot.md),
[implementation/small-runtime.md](implementation/small-runtime.md), and
[implementation/preload-comparison.md](implementation/preload-comparison.md).

The reciprocal variable-to-small policy inspects at most four owner FIFO
entries, drains at most 4,096 pages, preserves one reuse container, and uses the
existing exact decommit transaction for proved-empty excess containers. Its
explicit sparse/dense VMA split cuts the eight-round alternating workload from
4,336 to 248 nalloc minor faults and reduces the median from 1,320.724 to
1,164.142 ns/pair. This remains slower than system malloc's 1,068.597 and
mimalloc's 1,084.515 ns/pair, while nalloc cleanup RSS is 21,304 KiB versus
about 3.1/3.3 MiB. Jemalloc records 208.021 ns/pair and zero faults at 85,472
KiB cleanup RSS. The one-way medium-to-small row still pays 4,241 faults because
it must first-touch a fresh 16-MiB small arena. These results select the bounded
portable handoff but make small preparation/commit geometry the next explicit
optimization target. See
[`2026-08-31-variable-small-vma-policy-comparison-wsl2-aarch64.txt`](../benchmark-results/2026-08-31-variable-small-vma-policy-comparison-wsl2-aarch64.txt).
The bounded reclaim symbol costs 1,024/1,084 bytes with GCC/Clang; complete ELF
`.text` grows by 1,536/1,696 bytes while public hot symbols, TLS, BSS, and
metadata remain unchanged. Correctness, sanitizer, TSan, portability, assembly,
and footprint evidence is in
[`2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt`](../benchmark-results/2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt).

The selected dense-small follow-up keeps the first owner chunk sparse and
retains each second-or-later freshly claimed chunk in one complete owner-only
transaction before its first slab. It adds no TLS, arena, bitmap, BSS, or
fast-path byte. On the same five-repetition comparison, the one-way
medium-to-small median falls from 5,909.604 to 2,381.951 ns/pair and timed minor
faults fall from 4,241 to 664 without material cleanup-RSS growth. The
alternating median falls to 1,078.165 ns/pair with the existing 248 faults; the
touched 32-KiB batch-one median remains 5.054 ns/pair with zero faults because
its first chunk stays sparse. The complete fresh-chunk transaction measures
1,412 ns wall / 1,395 ns CPU median outside repeated allocation. See
[`2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt`](../benchmark-results/2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt).

Counter-free statistics complete the Phase 5 inspection boundary. The
96-byte owner output scans at most eight ordinary chunks and the 96-byte
variable-slot output scans the fixed extent partition's generated extent
capacity. Remote returns are
reported separately from live allocations; committed physical state is not
guessed for quarantined or unresolved units. The current G1 one-chunk owner
scan measures 1.28--1.34 microseconds and its complete 112-group/24,004-extent
extent scan measures 290--310 microseconds. No runtime or allocator metadata
layout grows. See
[implementation/allocation-statistics.md](implementation/allocation-statistics.md).

## 9. Phase 6: density and reclamation policy

### Deliverables

- Replaceable dense/sparse hysteresis and bounded densest-partial selection.
- Node-local retained empty page/chunk cache.
- Portable threshold/epoch reclamation driven only at allocator preparation
  boundaries. Establish time and RSS wins before adding Linux/Windows pressure
  adapters; those adapters remain later optional inputs, not the initial
  policy.
- Manual purge/pressure hooks. Owner-local reclamation, stateless node
  coordination, checked single-node process composition, and a non-waiting
  Linux `nalloc_purge` step are complete. It uses 65,520 bytes of caller-stack
  scratch and one 64-byte BSS claim/cursor line without changing malloc/free or
  TLS. Registered-owner safe points now reconcile their complete variable-
  container chain and drain remote slab returns before reporting. A complete
  empty current/queue-head chain retires linearly in one safe point up to the
  4,096-page owner ceiling; a live current still permits only one arbitrary
  interior unlink per class. No live owner scans the shared extent pool.
  Multi-node publication, default targets, and automatic pressure integration
  remain. An experiment-only, allocation-free cgroup-v2 snapshot/delta model
  and Linux child-command probe establish the scoped pressure input. A bounded
  transient service shows stale retention crossing `memory.high` while an
  explicit purge avoids all pressure events; trigger cost, cadence, hysteresis,
  and refault protection still gate the default. See
  [implementation/runtime-reclamation.md](implementation/runtime-reclamation.md),
  [implementation/process-reclamation.md](implementation/process-reclamation.md),
  [implementation/owner-cache-retirement.md](implementation/owner-cache-retirement.md),
  and [experiments/cgroup-pressure.md](experiments/cgroup-pressure.md).
- Recycle before grow. At the hard eight-chunk owner ceiling, small refill now
  inspects at most one current slab in each of 40 classes, releases exactly the
  first proved-empty slab, retries once, and stops. It performs no VM call and
  leaves repeated allocation/free unchanged. The 32-KiB to 64-byte phase-change
  median is 9.375 ns/pair versus 13.086 for the best available competitor;
  nalloc RSS remains flat and slightly below jemalloc, while system/mimalloc's
  much lower cleanup RSS keeps portable physical retention as the next gate.
  See [implementation/small-runtime.md](implementation/small-runtime.md).
- Exact owner-exclusive eager retained-run transaction. Initial checkpoint
  complete for ordinary 1--512-page ranges, including failure quarantine and
  huge-advice invalidation; see
  [implementation/retained-reclamation.md](implementation/retained-reclamation.md).
- Compact bounded retention selection. Initial checkpoint complete with an
  eight-byte caller policy, 12-byte result, complete pre-VM arena validation,
  whole-retained-chunk preference, partial-run minimum/budgets, and no
  persistent state; see
  [implementation/retention-policy.md](implementation/retention-policy.md).
- Aggregate node retained-page budget. Stateless two-pass linear owner plus
  constant shared apportionment, protected-floor behavior, ineligible
  participant accounting, one shared-medium/large retained-page limit,
  failure-atomic output, combined production-ceiling model tests, and Release
  benchmarks are complete. The request/report transport and stateless bounded
  coordinator composition are also complete. See
  [implementation/node-retention-budget.md](implementation/node-retention-budget.md).
- Lock-free node maintenance transport. One cache-line node request, one
  token-bound owner page limit, and one token/request-generation report are
  complete. Report publication is O(1); reclaim publication is one bounded
  4,095-slot pass; owners never retry or wait. The common exhausted-allocation
  transition now performs one relaxed request hint and consumes `REPORT` or
  `RECLAIM` out of line before refill; repeated prepared malloc and every free
  path remain unchanged. One bounded coordinator pass now converts matching
  reports into planner input; missing live owners are charged at their full
  capacity and never awaited. Shared-pool observation and bounded scheduling
  are complete. See
  [implementation/node-maintenance.md](implementation/node-maintenance.md) and
  [implementation/node-reclamation.md](implementation/node-reclamation.md).
- Exact shared page-container reclamation. One selected empty extent is
  O(1) exact-claimed before a bounded external-descriptor scan and one payload
  decommit; success publishes a zero prefix before pool release, while uncertain
  VM work quarantines and retains the claim. Mechanism, failure injection,
  protected-payload tests, and Release benchmarks are complete. Its bounded
  shared policy is also complete: an eight-byte page/scan/call policy,
  four-byte descending cursor, and 16-byte report exclude over-goal extent classes,
  skip races, and invoke exact decommit without a retained directory. One full
  external-metadata observation reads atomic head state/count words only in
  ever-searched groups, skips untouched metadata pages, and separates
  reclaimable from protected pages without payload access. Its monotonic group
  summary reuses existing padding and reduces fresh G1 observation from about
  342 to 0.851 microseconds. Aggregate coordination and scheduling are complete;
  checked process/manual invocation is also complete. See
  [implementation/extent-retention.md](implementation/extent-retention.md) and
  [implementation/page-slot.md](implementation/page-slot.md), and
  [implementation/process-reclamation.md](implementation/process-reclamation.md).
- Reserved/committed/retained-dirty/lazy-reclaimable/eagerly-discarded and
  resident-estimated payload/metadata telemetry.
- THP/chunk policy hook. The VM backend exposes optional prefer/avoid advice;
  ordinary chunks require full descriptor density, while 2-MiB medium
  containers defer advice until the first prepared container exhausts. Large
  containers advise complete committed huge-page subranges immediately.
  Sparse-chunk demotion, broader adaptive thresholds, and telemetry remain; see
  [implementation/huge-page.md](implementation/huge-page.md).

### Workloads and gates

- Sparse immortal survivors, bimodal lifetime, phase changes.
- Decommit/immediate reuse loops, dense-vs-spread equal-live-byte cases.
- Pressure/purge/reuse and huge-page hole cases.
- Report object/page/RSS fragmentation with absolute values.
- Improve target sparse-survivor RSS/page density within a recorded throughput
  budget. Bounded variable-slot returned-range reuse completes the first
  measured step; automatic retention pressure and broader lifetime shapes
  remain.
- Avoid pathological discard/refault loops and bound metadata RSS under churn.

The initial immediate-reuse, reuse-delay, phase-change, huge-page-hole,
full-owner retained-ceiling, and targeted pageout workloads are complete; see
[experiments/retention-workloads.md](experiments/retention-workloads.md) and
[experiments/retention-delay.md](experiments/retention-delay.md), and
[experiments/retention-ceiling.md](experiments/retention-ceiling.md), and
[experiments/targeted-pageout.md](experiments/targeted-pageout.md). They
validate exact logical/committed/RSS accounting and preserve the existing
whole-retained-chunk selection priority. Targeted pageout is not a true
  pressure signal. The first bounded-cgroup phase change measured a
16-MiB freed small phase followed by a 64-MiB useful medium phase stays below a
72-MiB high watermark under system malloc, while retained nalloc records 32
high events and about 9.26 ms of full-pressure stall; an explicit zero-target
  purge recorded neither. The later portable transition policy now reclaims
  complete empty small chunks before the first page container and wins the
  same synthetic phase on both median time and peak RSS without consulting the
  cgroup or `/proc`. Broader phase distributions, cleanup retention,
  reuse/refault protection, TLB counters, and cross-platform runs remain before
  a general automatic policy can be selected.

The first checkpoint freezes the policy-neutral inverse payload transaction,
not a discard threshold. On the measured WSL2 AArch64 host, a complete
decommit+recommit lifecycle costs about 1.36 microseconds for one page and
2.18--2.21 microseconds for a 512-page/2-MiB run, excluding later payload
faults. The small marginal cost supports preferential whole-chunk batching, but
the automatic policy remains gated on RSS, reuse, and refault workloads. The
implemented selection pass costs 1.55--1.58 microseconds to validate/capture one
chunk and 12.48--12.98 microseconds at the eight-chunk ceiling. A complete
whole-chunk select/decommit/recommit lifecycle costs 4.72--4.84 microseconds,
again excluding later payload faults. These are bounded cold-path costs, not
malloc/free overhead.

## 10. Phase 7: interposition and C++

Status: constrained Linux C allocator and separate-process local, remote-free,
mixed-lifetime, and scaling workloads are implemented; measured C fast-path
optimization is active before general interposition compatibility and C++.

The exact `libnalloc.so` target exports prefixed and normal malloc-family names
from one implementation, bootstraps a 960-byte process composition root
without public allocation, and registers the 448-byte owner state in
initial-exec TLS beside 40 lazily bound 24-byte class cursors and one 24-byte
recent-slab return lane (1,432 bytes total). Singleton publication
is one-writer release/acquire; a
contender never spins, while a registered thread performs no singleton atomic
on ordinary malloc/free. A real CTest child not linked to nalloc reaches the DSO
through `LD_PRELOAD`, covers C allocation semantics, and exercises remote free
plus owner drain across pthreads. This preview is for dedicated child-process
measurements: automatic TLS teardown/reaping, bootstrap contention fallback,
foreign-allocator forwarding, `fork()`, and arbitrary loader/unload order remain
gates before general interposition. The contract and evidence are in
[implementation/allocator.md](implementation/allocator.md).

The first measured fast-path pass is complete: public free reuses its derived
page and loaded descriptor, while the one public malloc path inlines trusted
dispatch and retains out-of-line refill/regime work. The subsequent compact
owner-local reuse queue is also complete. Every exhausted allocation slab is
appended before any remote return can arrive; later occupancy changes request
density reorder of only that complete circular queue, and retirement unlinks
directly. It uses four bytes of
existing external local-record padding and no additional TLS/mapped metadata;
allocation policy no longer reconstructs reuse membership by scanning an owner
arena. The severe 4--32-KiB repeated-refill scan cliff is removed. A subsequent
24-byte prepared TLS return lane removes repeated descriptor/class/owner
discovery for recent slabs, while an out-of-line consumer of the already-
published dense page descriptor handles older slabs without a TLS search. The
allocation adds 41 biased zero-is-exhausted slab references and uses the
remaining owner-local record bytes as a 21-ID cache plus one two-byte
contiguous sequence. The
ordinary attempt therefore runs before registration/state testing; zero or
consumable exhaustion enters the exact out-of-line transition. Current 64-byte
batch-1 and batch-1,024 measurements beat the same-session system, mimalloc,
and jemalloc cycle totals. An all-C40 follow-up separates the hit from refill
policy: nalloc wins all 40 batch-1 class-boundary cases against the best measured
alternative, but only one of 40 batch-16 cases. The first transition cliff is
at the 2,048-byte class with 12 slots per slab, and one-slot classes at 16 KiB
and above also lose to the system allocator and mimalloc. The first upper-class
capacity checkpoint is now implemented: removing the generator's page penalty
raises the 2-KiB class to 64 slots. A later measured exception raises the exact
32-KiB class to 16 slots in 128 pages/512 KiB while all other classes retain
the existing 32-page/128-KiB ceiling. It adds no common-hit instruction.
Focused diagnostics improve both cliffs and a mixed upper-small batch. The
first medium-container transition now prepares the upper-small external
bitmap pages: the one-way handoff falls from 48 timed faults and 340.824 ns to
zero faults and 81.250 ns, at a 192-KiB earlier-residency cost and 128-byte DSO
`.text` increase. Production also enables the
existing hard-capacity sparse fallback: dense allocation remains preferred
while the arena can grow, but a full eight-chunk owner consumes already-
published sparse free slots before failing. Quiet-host C40, Windows commit-
charge, multithread local/remote, and broader randomized workloads remain
gates. See
[implementation/small-shape-capacity.md](implementation/small-shape-capacity.md).

The remote transition drains and consumes `slab[class]` before general policy.
For queued slabs, the exact reuse queue replaces the arena cursor and
immutable-span scanning: normal refill advances `remote_poll_page` through at
most four queued slabs, independently observes local availability
and remote pending, and
creates only after no reusable state is found. Five optimized two-million-pair
64-byte producer/consumer samples have a 13.794-ns/pair median, zero timed page
faults, and flat timed RSS; the same interleaved workload records 83.752 ns for
jemalloc. This remains a targeted WSL2 result, not an allocator-wide ranking.
Public hot paths, TLS, `.bss`, and remote-writer cost are unchanged. The final
independent poll representation reduces the DSO by 544 `.text` bytes relative
to the pre-change baseline. See
[implementation/remote-polling.md](implementation/remote-polling.md).

The current code-size checkpoint preserves the distinct small and variable-page
hit bodies but funnels exhaustion through one regime dispatcher. Medium and
large differ only while selecting the target passed to their common transition;
small consumes its already-classified class. Duplicate allocator and small refill
wrappers are deleted. Release section granularity leaves the independently
usable static core intact while omitting its unreachable sections from the
Linux DSO. GCC/Clang `.text` falls by 27.5%/28.5% from the preceding commit with
no hot-symbol, TLS, BSS, metadata, or synchronization growth. See
[implementation/allocator.md](implementation/allocator.md).

The next trim preserves those fast-path boundaries while removing work inside
them: zero-to-one normalization moves behind exhaustion, the transition packs
the existing class or page geometry without general reclassification, and the
slow dispatcher trusts the canonical route supplied by its production callers.
GCC shortens the 64-byte allocation hit by one instruction; both compilers
remove 120 bytes from the allocator transition. Focused batch-one and
transition-heavy probes retire fewer instructions, but the short unpinned time
samples remain smoke evidence rather than an allocator-wide ranking. See
[implementation/allocator.md](implementation/allocator.md).

The comparison workload now prepares single/mixed sizes and churn indices
before timing, records timed faults plus initial/pre-timed/post-timed/cleanup
RSS, and executes local FIFO/LIFO, page-touch, producer/consumer, independent-
thread, and sparse-lifetime phases. A shell driver keeps the controller on the
system allocator and launches a fresh child for each allocator/sample, with a
fixed small/medium/large matrix and explicit competitor discovery. This closes
the workload-infrastructure item, not the evidence item: quick samples are
functional checks, and the optimized repeated matrix, counter capture, and
analysis remain required. See
[implementation/preload-comparison.md](implementation/preload-comparison.md).

### Deliverables

- Optional C symbol interposition and allocation-free bootstrap. The initial
  startup-preload-only Linux checkpoint is implemented as `libnalloc.so`.
- Full scalar/array, sized, aligned, and nothrow new/delete matrix.
- Isolated exception-enabled new-handler/throwing adapter.
- Fixed/class/typed helpers and optional `nalloc::allocator<T>`.
- Measured hot-class inline list; all others share code.
- LTO/static/shared TLS evaluation.

### Verification

- C/C++ ABI executables and every new/delete pairing.
- Constructor-failure cleanup, new-handler retry, nothrow, sized validation.
- Loader, initialization, teardown, and fork scenarios.
- Multi-TU/ODR/visibility tests.
- Ordinary `new T`, typed helper, C API, LTO/linkage benchmarks and assembly.

### Gates

- No per-type machinery.
- Only a measured subset of classes fully inline.
- Throwing semantics work while core remains no-exception/no-RTTI.
- C++ speedup justifies binary growth.

## 11. Phase 8: NUMA and optional hardening

### NUMA

- Topology discovery, thread-node policy, node-local sourcing/retention, bounded
  cross-node fallback, and node telemetry.
- Gate: local allocation preserves owner-local page mutation; cross-node
  fallback uses the same lock-free claim protocol and improves locality/scaling
  without material single-node regression.

### Hardening

- Mapping guards, immutable-table read-only state, optional debug guards.
- Linux MPK probe, cold-metadata mode, optional allocator-domain mode, and
  signal/thread initialization.
- Gate: publish cycles/op and `.text`; no mode defaults without an acceptable
  budget, and no normal mode wraps malloc/free with `mprotect()`.

## 12. Phase 9: portability and release candidate

### Deliverables

- Production Linux x86-64 and Windows x64 backends.
- AArch64 port as hardware permits and non-4-KiB testing.
- Smaller/segmented geometry fallback.
- Stable headers, install/export config, version/license/documentation.
- Pinned reproducible competitor builds and full limitations report.

### Release gates

- Every invariant has a named test/review check.
- Long randomized multithread stress passes.
- C/C++ conformance/interposition suites pass.
- Report covers throughput, scaling, remote free, faults, RSS, fragmentation,
  metadata, counters, and `.text`.
- Claims are limited to measured configurations.
- System allocator, current jemalloc, and current Google TCMalloc run as
  identical child-process workloads.

## 13. Benchmark organization from day one

```text
benchmarks/primitives/     mechanism Google Benchmarks
benchmarks/api/            fixed/random API throughput/latency
benchmarks/threading/      local/remote/producer-consumer/scaling
benchmarks/fragmentation/  lifetime and sparse-survivor workloads
benchmarks/vm/             commit/discard/refault/RSS/faults
benchmarks/cxx/            fixed new/delete and assembly probes
benchmarks/compare/        child-process allocator matrix/report driver
```

Google Benchmark handles in-process primitives. The comparison driver uses
separate executables so interposition cannot corrupt the harness. Platform tools
(`perf` initially) collect counters around child workloads.

Every performance change reports repeated-run median/variability, cycles/time
and ops/s, memory metrics where relevant, hot/template `.text` delta, compiler,
flags, allocator revision, affinity, page size, and THP state.

## 14. Bounded packages for subsequent agents

1. **CMake foundation:** Phase 0 only; no allocator behavior.
2. **Geometry probe:** reservation experiment/report, no production VM.
3. **Class generator:** complete; generated C40 records and arithmetic mapper,
   no runtime allocation.
4. **IDs/geometry:** complete; compact types, checked arithmetic, fixed profiles,
   generic shadow mapping, conversion tests, and benchmarks.
5. **Bitmaps:** complete local/atomic slab operations plus the 512-page chunk
   leaf/summary and within-chunk first-fit run mechanism.
6. **Descriptor:** complete; generated 8-byte encoding, canonical constructors,
   inline routing extraction, strong chunk-local page ID, tests, and benchmarks.
7. **VM/bootstrap:** injected interface, Linux/Windows lifecycle, thirteen guarded
   arithmetic windows, bounded eager commit root, G16/G4/G1 transactional
   fallback, two-level primary metadata commitment, and three-level run/slab
   commitment complete.
8. **Page allocator reference:** chunk-local runs, compact exact directory, and
   caller-selected VM-integrated locked shard are complete as a model, rollback
   oracle, and contention baseline; they are not the production synchronization
   path.
9. **Lock-free chunk ownership:** complete for the Phase 2 boundary; the
   64-byte atomic 256-chunk claim group, eight-byte lifecycle/owner-generation
   word, and eight-byte
   metadata commit-unit lifecycle plus its guarded arithmetic planes and VM
   transaction are complete. The 4,224-byte top-level advisory directory and
   80-byte/eight-chunk owner-local page arena add bounded selection, guarded
   acquisition, atomic-free local page ranges, empty retirement, stale-summary
   repair, and skip-don't-wait independent-page progress. Owner registration,
   bounded abandoned-domain discovery, and compact arena serialization are
   complete. Stable-domain recovery now restores the exact arena only after
   committed-metadata preflight and external-state validation, with rejection
   rollback. Current remote returns are reconciled by allocation-unit bitmap
   drain after stable-domain adoption. The
   guarded node pool and production owner-domain transaction now register that
   arena against a real slot and recycle it only after complete final close.
10. **Descriptor publication:** complete for slab, slot-range start, and
    large descriptors. The retired exact `PAGE_RUN` kind is noncanonical.
11. **Slab head:** complete as a 32-byte immutable per-chunk record with
    separate 64-byte owner and remote-return lines. The earlier atomic
    per-allocation run head and guarded resolver were removed.
12. **Local slab:** guarded C40 slab records, create/publish, owner-local
    allocation/free, payload commitment, empty retirement, compact
    `slab[class]`/reuse policy state, complete circular reuse queues, density reorder,
    direct cold unlink, and randomized model stress are complete. The exact
    then-432-byte pointer-free thread state, immutable runtime context, automatic
    bounded chunk refill, arithmetic local-free
    routing, and nonblocking close complete the explicit small-runtime engine.
    Public normal-signature allocation symbols remain Phase 7.
13. **Abandoned ownership:** registry state, bounded node-local discovery, and
    the compact immutable owned-chunk manifest are complete and connected to
    exact arena validation, rollback signaling, and stable-domain reactivation
    without rewriting live descriptor ownership. Slab remote bitmap
    drain, descriptor retirement, page-bitmap return, and terminal domain
    quarantine are complete. Guarded manifest mapping is complete. Guarded registry placement, lock-free range allocation, and
    nonzero-range abandoned discovery are also complete. The guarded node pool
    prepares its complete range before publishing direct scanning, and compact
    owner-domain registration/final close now consume it without fixtures.
14. **Remote return:** immutable descriptor routing, one release bitmap
    RMW, exhaustion-triggered owner drain, routed small-runtime free, exact
    circular-queue discovery, direct slab drain-and-consume, and final close
    drain are implemented without new persistent metadata. Stable-domain
    abandonment, range-aware one-winner
    reaping, live reabandonment, exact-empty slab/chunk retirement, final remote
    return progress, and resumable close use an 88-byte caller-owned cold
    handle without growing owner state. The current unified variable-page
    composition and biased-reference entry contract use 448 bytes per owner.
15. **Medium and regime policy:** variable 9..256-page owner-local slot ranges,
    retained payload state, one-OR remote return/drain, abandoned
    reconciliation, and generated size/alignment routing are complete. The measured 32-KiB small
    boundary is selected. The 1-MiB medium/large cutover remains the generated
    provisional default, while the 256-KiB record remains for renewed
    variable-large comparisons. Exact adjacent-suffix claim,
    versioned descriptor/head replacement, same-owner grow/shrink, and realloc
    move fallback are complete without metadata growth.
16. **Page-slot containers:** generated extent classes supply aligned backing
    containers rather than allocation slots. One 24-byte owner cursor consumes
    exact page ranges from a bound container; segmented external bitmaps provide local
    and one-OR remote return. A four-entry scan removes queued containers
    from an owner FIFO reuse queue; unbinding and misses append in O(1),
    and close/reaping discovers them through page-slot segment-head markers. The
    marker acquire now establishes one ownership/mapping boundary for
    rollover, removing repeated per-segment and per-return commitment-tree
    resolution while retaining semantic corruption checks. The focused
    batch-16 A/B reduces retired instructions by 60.3% and branches by 68.3%
    with no metadata or public hot-path growth. The shared page-slot drain
    now writes detached words directly, omits redundant popcounts, and uses a
    relaxed empty-word hint before acquire exchange; the next focused A/B
    removes another 30.3% of instructions and 28.8% of branches without DSO
    `.text` or metadata growth. The
    fixed-slot/direct implementation, APIs, dispatch, tests, and benchmark were
    removed. Focused correctness, GCC/Clang Release assembly and `.text`,
    focused ASan/UBSan and TSan, dependency-free GCC, and Windows x64 gates
    pass, including the complete 402-test sanitizer suites. Longer powered
    RSS/fault and mixed-lifetime measurements, scaling, TCMalloc, and
    remote-contention gates remain.
17. **Shared page containers:** production-connected; checkpoint gates pass.
    The eight existing 2-MiB chunk page bitmaps now provide exact availability
    for variable allocations and fixed-slot slab refill. Existing segment-local
    and atomic lines retain start-return semantics; owner drain expands starts
    through external descriptors. The six-range cache, live counter, and
    omitted-hole repair path are gone. The first container is the existing
    generated 16-MiB form and has no small/variable type. Existing descriptors,
    owner FIFO, return records, claim mechanism, and VM transactions remain
    authoritative. The production small path no longer acquires ordinary
    chunks; its standalone reference mechanisms remain test-only. Generated
    claims above 16 MiB remain dedicated single-allocation containers with
    exact payload-prefix commitment. Requests above 1 GiB remain a later
    separately budgeted design. See
    [implementation/shared-page-containers.md](implementation/shared-page-containers.md).

Only the dedicated Phase 7 shared target introduces public malloc
interposition. Core, GoogleTest, Google Benchmark, and sanitizer executables
remain non-interposing unless a child is explicitly launched with
`LD_PRELOAD=libnalloc.so`.

## 15. Open decisions

| Decision | Candidate | Resolve |
|---|---|---|
| Payload reservation | G16 then G4/G1 | Phase 0A |
| Pages/chunk | 512 | Phase 0A |
| Dense descriptor | implemented tagged 8 bytes | Phase 1 complete |
| Classes | 40 plus 44/48 competitors | Phase 0A |
| Slots/slab | at most 256 | Phase 0A |
| Max slab | 128 KiB normally; 512 KiB for exact 32-KiB class | Phase 7 measured |
| Small threshold | 32 KiB selected for C40/4-KiB profile | Phase 5 measured |
| Variable target cutover | 1 MiB provisional default; 256 KiB retained for comparison; not a support ceiling | shared-container policy measurement |
| Compact range ceiling | 1 GiB from current 20-bit page count | retain; larger-allocation design follows shared-container integration |
| Candidate queues | one 32-bit tail/class plus 64-bit C40 reorder word | Phase 4 exact discovery complete |
| Page-pool synchronization | owner-local chunks plus atomic claim plane | Phase 2 |
| Claim summaries | advisory hierarchy plus bounded leaf fallback | Phase 2 |
| Density thresholds | unset per-class policy | Phase 6 |
| Remote drain | low/empty local bits | Phase 4 |
| Live-owner stealing | disabled | invariant |
| Abandoned-owner adoption | one-reaper CAS; empty-only reuse implemented | Phase 4 |
| Multi-chunk backing | current generated containers; share exact page ranges between slabs and variable allocations | package 17 |
| Discard mode/delay | adaptive retained cache | Phase 6 |
| Fully inlined classes | measured subset | Phase 7 |
| MPK | optional cold/hardened | Phase 8 |

An open policy decision is not permission for general-purpose machinery. Build
the simplest mechanism that permits the named experiment.
