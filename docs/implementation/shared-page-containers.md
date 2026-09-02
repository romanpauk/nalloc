# Shared page containers

Status: production-connected measured checkpoint; fixed-slot slabs and variable
ranges share the generated 16-MiB container provider, 2026-09-02

## Decision

Use the existing page-container representation as one common cold page
provider for fixed-slot slabs and variable allocations.

The existing geometry already reserves one external 128-byte
`nalloc_chunk_page_bitmap` for every 2-MiB payload chunk. Those eight records
become the authoritative page-availability map for a 16-MiB container: one bit
per native page, where one means available. Range reservation clears every bit
in the exact range; owner return sets every bit. Existing segment-local and
atomic remote-return lines continue to represent returned variable-allocation
starts. After draining those starts, the owner reads their external descriptors
and returns the corresponding complete page ranges to the chunk bitmaps.

A container has no allocation-form type. Its pages are either reserved by one
published child allocation or available to reserve. The descriptor at the
child allocation start remains the free-routing authority:

```text
container pages
    -> fixed-slot slab range    descriptor kind SLAB
    -> variable allocation      descriptor kind SLOT_RANGE
    -> available range          retained or fresh physical state
```

When an empty slab returns its page range, a later variable allocation may use
the same pages. When a variable allocation returns, a later slab may use them.
This is ordinary range return and reservation, not a container conversion.
There are no `SMALL`, `VARIABLE`, `EXTENT`, or `TRANSITION` container states.

The first production boundary uses the current 16-MiB generated container on a
4-KiB-page profile. It contains eight 2-MiB geometry chunks and 4,096 native
pages. A request larger than 16 MiB keeps the generated extent-class claim mechanism
but owns that claim as one dedicated variable allocation; unused suffix pages
remain uncommitted rather than entering a second range allocator. This retains
support through 1 GiB without retaining the six-range cache. Requests above the
current 1-GiB representation ceiling remain unsupported until this smaller
design is integrated and measured.

This design intentionally does not add a buddy tree, a root manifest, a node
lifecycle plane, split/coalesce transactions, or a new extent representation.

## Change contract

Mechanism and policy owner:

- A small reusable page-container helper owns exact owner-local page-range
  reservation and return inside an already-owned container.
- The helper composes the existing per-chunk page bitmaps and replaces the
  variable runtime's bounded six-range cache. It does not create another
  availability representation.
- Existing fixed-slot slab code owns slot allocation, local/remote object
  return, drain, and slab-empty detection.
- Existing variable allocation code owns its current range/cursor and
  local/remote allocation return.
- Existing generated extent classes and the extent-pool claimant remain the initial cold
  source of complete containers.
- Policy chooses range search direction, the 16-MiB initial container target,
  retention, discard, and huge-page advice.

Mutation and cache-line ownership:

- The container's range state is modified only by its owner and only at slab or
  variable-range transitions.
- Small allocation continues to modify only the current class slab's
  owner-local bitmap.
- Variable allocation continues to modify only its current owner-local cursor
  and one external start descriptor.
- Same-owner free modifies only the allocation form's existing owner-local
  return state; it does not expand or return a page range synchronously.
- A remote free modifies only the existing isolated remote-return bitmap for
  the slab or variable segment. It does not modify container range state.
- The owner returns pages to the container only after it has acquire-drained
  remote returns and proved the child allocation empty.
- Existing container claim/release atomics remain cold global transitions. No
  new shared mutable cache line is introduced.

Input dimensions and production ceilings:

- Native page size remains a runtime geometry property. Concrete sizes below
  use 4 KiB.
- One geometry chunk is 512 pages or 2 MiB.
- The first shared container is exactly eight chunks, 4,096 pages, or 16 MiB.
- One range operation examines at most eight chunk segments and at most 64
  64-bit availability words. These are one bounded dimension, not nested
  independently growing collections.
- Fixed-slot classes below 32 KiB remain at most 128 KiB and 32 pages. The
  exact 32-KiB class has one measured 512-KiB/128-page shape with 16 slots.
- A fixed-slot slab range does not cross a 2-MiB chunk boundary. Variable
  prepared ranges may cross at most the eight chunks in a shared container.
- The compact variable representation retains its 20-bit page-count and
  32-bit requested-size limits.
- No new persistent mapped or global metadata record is permitted in the first
  production slice. Existing container heads, segment bitmaps, chunk page
  bitmaps, slab records, descriptors, and compact IDs must be reused. A later
  measured entry-path checkpoint may cache direct external-metadata routes in
  owner TLS, but cannot change container authority or payload layout.
- The current container's owner-only six-range cache and live-allocation
  counter are removed. Availability and complete emptiness are derived from
  the exact page bitmaps after remote drain. The compact container-chain link
  moves into already-reserved owned-head bytes and does not enlarge the head.
- The existing chunk-record plane reserves 128 bytes per 2 MiB, or 1,024 bytes
  per 16-MiB container. Its pages remain lazily committed. This design adds no
  reserved metadata byte; acceptance records the additional committed metadata
  pages when generated containers begin using those existing records.
- Upper-small preparation commits at most 64 existing bitmap-plane pages, or
  256 KiB per selected 16-MiB container. Sixteen pages already serve variable
  control in the current layout, leaving a measured 192-KiB early-RSS delta.

Common-path atomics, locks, OS calls, and payload accesses:

- Small allocation and same-owner object free are unchanged: zero atomics,
  locks, OS calls, global mutations, and payload bookkeeping accesses.
- Variable allocation and same-owner free are unchanged.
- Remote object or variable free remains one release bitmap OR and does not
  access payload.
- Page-container reservation and return are cold owner transitions. They use
  no atomic operation, lock, OS call, or payload access.
- Complete container acquisition may perform the existing global claim and VM
  preparation. It is never part of a prepared allocation hit.

Worst-case time and metadata/code-size budget:

- Exact range search is bounded by the 4,096-page container. It scans at most
  64 bitmap words and then modifies only the words intersecting the selected
  range. No returned-range cache, repair pass, or omitted hole exists.
- Container-empty proof examines the same fixed 64-word maximum and external
  descriptors required by existing retirement.
- The change targets approximately 1,000 net production C/header lines relative
  to the documentation checkpoint `cb719cc`. Tests, benchmarks, generated
  files, and documentation are excluded. The measured result is 1,057 net
  lines: 1,802 additions and 745 deletions, including the new source/header.
- At most one reusable page-container source/header pair may be introduced.
  Prefer extraction into existing files when that produces smaller code.
- No new metadata plane, ownership protocol, lifecycle state machine, or
  production-growing collection is allowed in this package.
- The pointer-free registered owner remains 448 bytes. The Linux adapter's
  production ceiling is 1,432 TLS bytes: 40 lazily bound 24-byte small-class
  cursors plus one 24-byte recent-slab return lane. Container/variable state
  remains the existing 24 bytes within the registered owner.
- The first integrated checkpoint may grow optimized DSO `.text` by at most
  2 KiB. After the obsolete separate small backing path is deleted, DSO
  `.text` must be no larger than the `004e395` baseline unless a measured win
  explicitly justifies the remaining bytes.
- Net production source should shrink after the old source-specific refill,
  return, and reclamation branches are removed.

Publication, failure atomicity, and rollback owner:

- Complete container activation stays under the existing extent-pool/head
  transaction. The container is not selectable until its head and segment
  records are initialized.
- Range reservation is owner-only. It first finds and validates one exact
  range, then removes that range from availability without a fallible step.
- Container activation commits/protects the complete 16-MiB payload mapping
  without touching it, then publishes initialized external metadata. Linux
  therefore faults physical pages on application first touch; Windows commit
  charge still covers the complete container. A slab child prepares and
  publishes only its external descriptor/bitmap state. A variable child
  publishes only its exact start descriptor.
- Known preparation failure returns the exact range to the container.
  Uncertain VM work quarantines the exact range using existing physical-state
  and descriptor rules; it must not make the pages available.
- Child retirement clears its descriptors before returning the exact range.
- Same-owner variable return may rewind the current cursor when it returns the
  most recent allocation. Other local and remote returns remain start bits in
  their existing isolated lines until owner drain reconstructs, retires, and
  returns their complete descriptor-defined ranges to the chunk bitmaps.
- A complete container can retire only after it is removed from owner
  selection, all remote-return sources are drained, all child descriptors are
  retired, and the complete range state is available. Existing head and extent
  release ordering then applies.
- Thread abandonment and adoption continue through the existing owner registry
  and page-container chain. A new root manifest is forbidden.

Focused correctness, scaling, assembly, and footprint evidence:

- Model exact reservation/return over 4,096 pages with deterministic randomized
  mixed slab and variable ranges.
- Test first/last page, every chunk boundary, full-container reservation,
  alignment, exhaustion, fragmentation, exact return, duplicate return, and
  corrupted external metadata.
- Inject failure before descriptor preparation, payload commitment, descriptor
  publication, and rollback publication.
- Protect payload pages while reserving, returning, draining, retiring, and
  reusing ranges.
- Exercise local and remote slab frees, local and remote variable frees,
  owner exit, adoption, and final container retirement.
- Compare GCC and Clang Release assembly for small allocation, same-owner free,
  remote free, and variable allocation. Those prepared hits must not grow.
- Record DSO `.text`, TLS, BSS, persistent metadata, committed metadata pages,
  page faults, RSS, and huge-page state.
- The acceptance workload must touch a variable phase, free it, allocate small
  slabs from the same container addresses, and show actual physical-page reuse.

## Existing mechanism to reuse

The production variable path already has the needed container mechanics:

- a generated extent-class extent claim supplies one complete backing container;
- one external owned head identifies the container and its owner;
- one external segment record per 2-MiB chunk already supplies separate
  owner-local and atomic start-return lines;
- the existing chunk-record plane already supplies one summarized exact page
  bitmap per 2-MiB chunk;
- one current cursor prepares repeated variable allocation;
- a compact-ID container chain supports owner maintenance and reaping;
- retirement clears descriptors and releases the complete claim only after the
  container is empty.

Generated claims above 16 MiB remain a deliberately simple dedicated route.
They publish one variable allocation, commit only its exact payload prefix,
and retain or release the complete generated claim after return. They do not
need child-range availability, and their unused virtual suffix is not physical
fragmentation. This is a policy constraint, not a second container mechanism.

The implementation must extract the page reservation boundary from this code.
It must not copy the page-slot mechanism and rename the copy.

The segment return bitmaps keep their current meaning and fast paths. The owner
alone expands each drained start into an available page range in the existing
chunk page bitmaps. The current six-range cache, overflow repair behavior, and
live-allocation count then have no authority and must be deleted rather than
maintained redundantly.

Conceptually, the reusable cold interface is:

```c
bool nalloc_page_container_reserve(
    ..., uint32_t page_count, uint32_t alignment_pages,
    nalloc_page_range *range);

bool nalloc_page_container_return(..., nalloc_page_range range);
```

`nalloc_page_range` should reuse an existing compact range representation if
one already has the required bounds. The exact API is frozen only after the
call sites show that it removes code rather than adding wrappers.

The helper performs no descriptor publication and no VM work. Its caller owns
the child transaction. This keeps mechanism and allocation-form policy
separate without creating a framework.

## Prepare, consume, and transition

Repeated allocation remains exactly as it is today:

```text
small
    size -> class -> current slab -> bitmap -> slot

variable
    requested pages -> current range -> cursor -> descriptor -> address
```

Only exhaustion reaches the shared provider:

```text
small slab exhausted
    reserve slab pages from current 16-MiB container
    prepare slab metadata and payload
    publish slab descriptor
    install current slab

variable range exhausted
    reserve pages from current 16-MiB container
    prepare payload and range metadata
    publish range state
    install current cursor

container cannot fit request
    retire it from current selection
    reuse an owner container or acquire another generated 16-MiB container
```

The page provider is therefore never consulted on an ordinary allocation or
free hit. The current slab and current range remain the prepared data.

## Density, retention, and huge pages

Range selection initially uses opposite directions without changing the
mechanism:

- fixed-slot slabs prefer low page IDs;
- variable ranges prefer high page IDs.

This tends to preserve a contiguous free interval while keeping pages used by
different allocation forms spatially separated. It is policy and must remain
replaceable.

Logical return does not imply physical discard. Returned pages preserve their
external `FRESH`, `RETAINED`, or quarantine state. Existing retention policy
decides whether to keep or decommit them. Whole 2-MiB ranges remain the
preferred huge-page and discard unit. Exact cross-form page availability is
now implemented, but opposite-end placement does not guarantee that
non-overlapping phases touch the same physical pages. That distinction is an
RSS policy result, not hidden by the logical-reuse claim.

The first sparse medium-origin container is the reciprocal handoff reserve, so
its cold activation prepares the bitmap metadata pages selected by the
128-page upper-small stride. There are 32 possible anchors and two isolated
64-byte-record planes. Page-granular commitment therefore has a 64-page,
256-KiB ceiling per 16-MiB container (1.56%). Variable-container control has
already made 16 of those pages resident; current measurements show 192 KiB of
earlier RSS, exactly the remaining 48 pages. Preparation uses the existing
portable per-page metadata transaction, is best effort, and publishes no
composite state. A failed page remains retryable when a slab later selects its
anchor. No payload is read or written, and no repeated allocation or free path
changes.

## Measured production checkpoint

The optimized GCC preload workload writes the first byte and every 4-KiB page
boundary in batches of 512 allocations. It alternates 128-KiB allocations
(64 MiB live) with 32-KiB allocations (16 MiB live). With a 1-GiB warmup
budget, nine CPU-pinned samples give nalloc a 147.572-ns/pair median, zero timed
minor faults, and 72,244-KiB timed RSS. Jemalloc records 217.678 ns and 85,468
KiB; TCMalloc records 332.010 ns, 769 faults, and 86,892 KiB. The 128-page
upper-small shape is essential here: 16 slots per slab reduce each 512-object
small phase from 128 slab transitions to 32.

The one-way 128-KiB-to-32-KiB phase exposes first-use metadata rather than
steady cycling. Lazy bitmap preparation records a 340.824-ns median, 48 faults,
and 67,820-KiB pre-timed RSS. Preparing those same pages during the selected
medium-container transition records 81.250 ns, zero faults, and 68,012 KiB.
That is faster than jemalloc's 221.096 ns and TCMalloc's 221.682 ns while using
396 KiB less timed RSS than jemalloc and 5,516 KiB less than TCMalloc. Direct
128-KiB allocation medians remain unchanged within noise: 6.067 ns for a
same-address batch-one cycle and 23.999 ns for a 512-object FIFO batch versus
6.079 and 23.413 ns with lazy preparation. The policy moves approximately 192
KiB of eventual metadata residency earlier; the direct medium-only process
therefore also records a 192--200-KiB pre-timed RSS increase.

At this shared-container checkpoint, GCC Release DSO `.text` was 82,284 bytes:
2,496 bytes smaller than the 84,780-byte `cb719cc` documentation checkpoint and
128 bytes larger than the immediately preceding lazy-preparation A/B. TLS was
496 bytes and BSS remained 1,224 bytes. The cold priming helper is 100
bytes on GCC/AArch64. Public `malloc` and `free` remain 416 and 212 bytes because
priming is reachable only from the out-of-line transition. Clang 22 emits a
108-byte helper and a 384-byte transition; its public `malloc`/`free` symbols
are 376/236 bytes. Both compilers keep the priming loop outside the repeated
allocation/free symbols.

### Entry-path follow-up

The later allocation-entry checkpoint binds one 24-byte cursor lazily for each
small class actually used. The zeroed cursor fails before metadata access, so
first use and exhaustion share the same transition. Non-small requests branch
at 32 KiB and consume the existing variable cursor directly; there is no TLS
sentinel cursor. Registered free reuses its one descriptor load, and an exact
variable frontier rewinds without re-resolving container ownership. The
exhausted frontier is page ID zero, which can never be a live payload page, so
that comparison replaces a separate state check.

This follow-up changes no mapped container metadata and keeps the registered
owner at 448 bytes. Linux allocator TLS is 1,432 bytes. Final GCC/AArch64 sections
are 84,172 bytes `.text`, 1,878 bytes `.rodata`, 1,432 bytes `.tbss`, and 1,224
bytes `.bss`; Clang 22 records 89,932/1,856/1,432/1,224 bytes. Both compilers'
repeated cursor-hit and exact-frontier paths contain no call or atomic
instruction. Seven 20-million-pair comparison samples give medians of 4.206 ns
for 64-byte batch-one and 4.965 ns for mixed-small FIFO, versus TCMalloc's 6.225
and 5.333 ns. A longer nine-sample 128-KiB batch-one comparison records 5.755 ns
for nalloc versus 5.952 ns for TCMalloc. Raw results are in
[`2026-09-02-cursor-routing-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-cursor-routing-final-wsl2-aarch64.txt)
and
[`2026-09-02-variable-frontier-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-variable-frontier-final-wsl2-aarch64.txt).

The complete raw commands, library hashes, environment, repetitions, faults,
and RSS are in
[`2026-09-02-upper-small-metadata-priming-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-upper-small-metadata-priming-wsl2-aarch64.txt).
The direct medium A/B is in
[`2026-09-02-upper-small-metadata-direct-medium-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-upper-small-metadata-direct-medium-wsl2-aarch64.txt).

Two rejected placement experiments are important:

- making both forms allocate toward high page IDs grew the alternating RSS to
  about 117 MiB;
- making both forms allocate toward low page IDs also grew RSS to about
  117 MiB and delayed returned-range reuse.

Directly retaining and refilling the current container grew the workload to
about 154 MiB. These results show that shared logical capacity is necessary
but not sufficient for minimum RSS: candidate ordering, returned-range order,
and physical-page placement must be evaluated together. The selected
opposite-end policy bounds retained RSS without refaulting. Collapsing RSS
after a phase remains the separate retention/discard policy; it must not add
work to ordinary allocation or free.

## Deliberate exclusions

This package does not implement:

- allocations above 1 GiB;
- an arbitrary-size global contiguous-run allocator;
- a binary or buddy backing tree;
- concurrent split or coalesce;
- owner root manifests;
- a new extent descriptor/head;
- NUMA migration or cross-owner live-container stealing;
- automatic pressure policy.

It also does not subdivide generated claims larger than 16 MiB. The resulting
virtual-capacity waste is accepted for this checkpoint; committed/RSS bytes
remain exact and are part of the measurement. Broader subdivision requires a
separate measured reason rather than generalizing the first provider.

Those concerns may be reconsidered only after the shared 16-MiB container is
production-connected and its performance/RSS benefit is measured. Larger
allocation support will be a separate design with its own code budget; it must
not make this provider generic in advance.

## Implemented order and remaining stop gates

1. **Exact page mechanism: complete.** `page_container` composes the eight
   existing chunk bitmaps and the variable runtime no longer has a six-range
   cache, live counter, overflow flag, or omitted-hole repair.
2. **Production small refill: complete.** Shared slab reservation, publication,
   empty return, and cross-form reuse run in `libnalloc.so`.
3. **Lifecycle composition: complete for the checkpoint.** Remote drain,
   owner maintenance, abandonment/adoption, exact empty retirement, and
   retained-extent reclamation use the existing owner chain.
4. **Separate production source: removed from dispatch.** The public allocator
   no longer acquires ordinary small chunks. The ordinary page-arena APIs remain
   as independently tested reference mechanisms and must not regain production
   reachability.
5. **Measurement: complete for this checkpoint.** The focused RSS/fault and
   exact-range evidence, nine-repetition competitor record, GCC/Clang AArch64
   assembly, and final footprint are recorded. The current follow-up passes 536
   development tests and 535 tests under each of ASan+UBSan and TSan.
   Dependency-aware clang-tidy, clang-format, dependency-free GCC Release, and
   MinGW x64 cross-compilation pass.

Stop and redesign if any of these occurs:

- net production source materially exceeds the approximately 1,000-line budget
  without a compensating executable-footprint reduction;
- a second container range representation appears;
- a new metadata plane or owner manifest appears;
- ordinary small or variable hits gain a branch, atomic, or metadata lookup;
- owner exit requires searching global container state;
- the first production-connected checkpoint is deferred behind another model
  or generalized mechanism.
