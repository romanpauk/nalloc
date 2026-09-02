# Page-slot allocation

Date: 2026-09-01

Status: production page-slot path shared by medium and large policy routes; 16-MiB page
containers also supply fixed-slot small slabs

## Boundary and representation

`nalloc_page_slot_runtime` is a 24-byte read-only composition of geometry, the
lock-free generated extent-class pool, and the VM backend. `nalloc_page_slot_cursor` is the
sole per-owner non-small allocation state and remains 24 bytes:

```text
page cursor              8 bytes  next page ID + available pages
container reference      4 bytes  biased page ID; zero means none
reuse head               4 bytes  owner-only FIFO
reuse tail               4 bytes  O(1) append
local return count        4 bytes  bounded adjacent-coalesce trigger
```

The registered owner is the only writer. A zero-filled record is a valid
exhausted state, so first use and ordinary exhaustion enter the same out-of-line
transition. The record adds no atomics or global access to a cursor hit.

Requests through 16 MiB use an untyped 16-MiB shared container. Requests above
16 MiB through the configured 1-GiB descriptor ceiling use one generated extent-class
claim as a dedicated variable allocation. Only the exact requested prefix of a
dedicated claim is committed. Its unused virtual suffix is not a second page
allocator.

## Payload and external metadata

Payload mappings contain only user bytes. No header, link, size, owner, bitmap,
or free-list node is stored in payload, including after free.

Each variable allocation publishes one eight-byte `SLOT_RANGE` descriptor at
its first page. It stores the exact page count and requested byte size. Interior
pages remain `RETAINED`, so exact-base validation and usable-size lookup require
only shadow arithmetic and never inspect payload.

A 16-MiB shared container is eight 2-MiB geometry chunks or 4,096 native pages.
The existing external 128-byte chunk bitmap supplies one exact availability bit
per page. The eight records therefore cost 1,024 logical metadata bytes per
container, or 0.0061% of governed payload, and introduce no new metadata plane.

Every 2-MiB segment also has the existing immutable head, owner-local returned-
start bitmap, and isolated atomic remote-return bitmap. A returned start is
expanded through its `SLOT_RANGE` descriptor during owner drain, after which
the complete exact range is returned to the page bitmap. There is no bounded
free-range cache, live counter, overflow state, or repair scan.

The 64-byte owner-only container policy line now contains only the FIFO link,
governed page count, generation, and shared/dedicated flags. Its remaining bytes
stay reserved. Remote writers never select or modify this line.

## Prepare, consume, transition

The repeated page allocation path is:

```text
load biased container reference
derive next page address
check alignment adjustment and available pages
advance the owner cursor
publish one external start descriptor
return the address
```

Normal page alignment has zero adjustment. A hit performs no lock, atomic,
global mutation, search, structural validation, VM operation, or payload
access. It consumes state whose geometry and ownership were established by the
transition.

A same-owner LIFO free rewinds the cursor when the allocation starts at its
exact frontier, retires the external descriptor, and performs no atomic or
payload access. The registered allocation route loads the descriptor once and
passes it directly to this operation; it does not reload or reclassify it in a
general deallocator. The exact nonzero frontier is also the bound-container
epoch proof: a zero/exhausted record cannot equal a live payload page, so no
separate container-state load is required. Other same-owner returns set one
ordinary owner-local start bit. A later frontier rewind coalesces at most 16
adjacent descriptor-defined local returns. A remote return performs one release
OR in the isolated remote line. Neither form interrupts a still-usable cursor.

On exhaustion the noinline transition:

1. validates the bound container and FIFO tail;
2. returns an unused shared-cursor suffix to the exact page maps;
3. appends the bound container to the FIFO;
4. removes and inspects at most four reuse entries from the FIFO head;
5. acquire-drains their remote start bitmaps and validates returned external
   descriptors;
6. retires returned descriptors and returns their exact page ranges;
7. reserves a fitting page range and installs the next cursor, or appends the
   miss at the FIFO tail; and
8. claims and publishes another generated container only after the bounded
   reuse search fails.

For a shared container, normal policy reserves a 512-page (2-MiB) batch when
possible and falls back to the exact request if fragmentation prevents that
batch. Search spans at most eight chunk records and 64 bitmap words. Variable
ranges prefer high page IDs. Fixed-slot slabs use the same page maps but prefer
low page IDs and never cross a 2-MiB chunk boundary. These directions preserve
one contiguous middle interval and reduce interference while allocations of
both forms coexist.

The reuse scan is bounded at four containers. Unbinding and misses
append in O(1), so a wide batch does not repeatedly put the newest full
container ahead of older entries. A container remains owner-local for most
of its lifetime; no paused owner can block another thread's progress.

## Container transaction

One container transaction owns claim, metadata preparation, VM accessibility,
publication, and rollback:

1. map `max(request, policy target, 16 MiB)` to a generated extent class;
2. atomically claim one complete extent;
3. prepare the external extent head and descriptor metadata;
4. begin a new head generation;
5. commit/protect the governed payload mapping without touching it;
6. apply best-effort huge-page advice selected by cold policy;
7. publish the governed descriptor span as `RETAINED`;
8. initialize the exact page maps for a shared container;
9. publish every segment head/local/remote record;
10. initialize the owner-only policy line; and
11. release-publish `OWNED(owner, control, extent class)` before the TLS reference.

On Linux, making the complete 16-MiB mapping accessible does not instantiate
payload pages; application first touch determines residency and NUMA placement.
On Windows, the current backend incurs complete-container commit charge. A
future incremental-commit policy must therefore preserve the same publication
and rollback ownership rather than silently changing this transaction.

Failure before publication releases only resources acquired by this
transaction. An uncertain partial publication, commit failure whose cleanup
cannot be proved, or failed claim release quarantines the exact extent. The
caller output is unchanged until the triggering allocation is fully published.

## Free ordering and remote drain

The owner-local return uses ordinary stores. The owner alone consumes that
state, so no ordering stronger than program order is needed. A remote writer
performs one release OR after the application handoff. Owner drain uses acquire
exchange; a racing return is either in the detached word or remains published
for the next drain. Descriptor retirement and exact page return occur only
after the corresponding bit was detached. The remote writer never changes the
owner cursor, page maps, FIFO, or payload.

Before ownership transfer or container retirement, every segment is drained.
The exact page maps must then prove all governed pages available. The owner
removes the container from TLS/FIFO selection before restoring segment records
or releasing the generated extent-class claim. Abandoned-owner reconciliation follows
the published head markers rather than reconstructing ownership from payload.

## Small-slab composition

Small refill calls the same provider for at most 128 pages. The provider keeps a
container bound across repeated slab refills, reserves a low-address
range contained in one geometry chunk, and returns only a compact page ID. The
slab transaction then prepares its existing external bitmap and descriptors.
An empty slab retires those descriptors before returning the exact page range.

The public allocation runtime no longer obtains ordinary small chunks. The
ordinary page-arena mechanisms remain standalone reference/test components and
are not a production fallback.

## Density, huge pages, and RSS

Logical free and physical discard remain separate. Shared containers allow
small and variable forms to reuse the same exact capacity, but normal free does
not call the OS. Opposite-end placement is the selected default because both
same-direction experiments grew the alternating workload from about 84.8 MiB
to about 117 MiB RSS. A direct-container refill experiment reached about 154 MiB
and was rejected.

The default policy's final nine-repetition touched alternating workload has a
72,244-KiB median timed RSS with zero timed faults after warmup for a 64-MiB
live peak. Pressure-driven discard is a separate policy and may trade retained
high-water-mark payload for later faults; it must not add work to the normal
allocation or free paths.

The first medium-origin container requests `MADV_NOHUGEPAGE` where supported;
subsequent dense containers and large-origin containers request huge-page
preference. Advice is best effort and never changes arithmetic or correctness.

## Ceilings and footprint

- shared container: 4,096 pages, eight chunks, 16 MiB at 4 KiB/page;
- page search: at most 64 bitmap words;
- slab reservation: at most 128 pages and one chunk;
- reuse search: four containers per transition;
- dedicated descriptor: at most 262,144 pages and 2^32 requested bytes;
- request support: 1 GiB;
- owner state: 24 bytes;
- container policy: one existing 64-byte owner-only line;
- new persistent metadata: zero reserved bytes and 1,024 logical existing
  bitmap bytes per shared container.

The production DSO uses 1,432 bytes of TLS: the 448-byte registered owner,
40 lazily bound small-class cursors, and one recent small-return lane. The
page-slot cursor itself remains the same 24-byte member of the registered owner
and adds no second TLS lane. BSS remains 1,224 bytes.

## Evidence and remaining work

GoogleTests cover exact bitmap modeling, chunk boundaries, alignment,
duplicate return, local/remote return, payload protection, cross-form reuse,
abandonment, reuse FIFO behavior, and empty retirement. Google Benchmarks
cover page reservation/return, variable cursor hits/transitions, and shared
small refill. The process-isolated preload workload records time, current/peak
RSS, faults, and competitor results.

The focused exact-frontier test proves an older allocation cannot rewind the
cursor while newest-to-oldest returns can. In the final GCC/AArch64 Release
comparison, nine 50-million-pair 128-KiB batch-one samples give nalloc a
5.755-ns median versus TCMalloc's 5.952 ns and the system allocator's 12.062 ns.
The final DSO has 84,172 bytes of `.text`; deleting the redundant epoch check
removed 96 bytes from the immediately preceding build. The raw comparison is
[`2026-09-02-variable-frontier-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-variable-frontier-final-wsl2-aarch64.txt).

The shared-container comparison is recorded in
[`2026-09-01-shared-page-containers-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-01-shared-page-containers-final-wsl2-aarch64.txt).
The page-slot/extent vocabulary migration preserves GCC and Clang instruction
shape and storage footprint; its complete gates and binary comparison are in
[`2026-09-02-page-slot-extent-vocabulary-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-page-slot-extent-vocabulary-wsl2-aarch64.txt).
NUMA-aware container sourcing and requests above 1 GiB remain later
policy/design work.
