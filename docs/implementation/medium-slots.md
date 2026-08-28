# Medium page-slot slab

Status: variable-slot slab mechanism and production medium integration
implemented; initial optimized GCC evidence recorded, 2026-08-26

## Decision

Medium allocation uses a slab of page-sized slots. Unlike a small slab, one
allocation consumes a variable number of contiguous slots. The archived
fixed-stride experiment showed that an active slab can remove
per-allocation VM work, but its homogeneous requested-size groups are not the
production mechanism. The medium repeated path consumes slots from one active
slab owned by one thread:

```text
route request to a slot count
if slot_count <= active.available_slots:
    first = active.next_slot
    active.next_slot += slot_count
    active.available_slots -= slot_count
    publish one external slot-range descriptor
    return page_address(first)
otherwise:
    transition out of line
```

All ownership, geometry, commitment, descriptor accessibility, and range
bounds are established before `active` is published. The consumer performs
one capacity branch and bounded unsigned page-ID arithmetic. It performs no
lock, atomic, OS call, global mutation, or payload access. A zero-filled
active record has zero available slots and therefore enters the transition
without a registration-specific branch.

## Change contract

Mechanism and policy owner:

- The page arena owns ordinary chunks and adds an allocator-agnostic isolated
  chunk state. Ordinary small-slab and page-range searches skip isolated chunks.
- The slot-range mechanism owns one immutable group head and separate local
  and remote returned-start bitmaps for an isolated chunk.
- Medium policy chooses which isolated chunk/free range becomes active, when
  returned starts drain, and when an empty group returns to the ordinary page
  arena.

Mutation and cache-line ownership:

- One owner thread exclusively writes the eight-byte TLS active range and the
  complete 64-byte local returned-start bitmap.
- Remote writers modify only the separately mapped 64-byte atomic
  returned-start bitmap. One free performs one release OR in exactly one word.
- The immutable group head is written before any slot-range descriptor can
  route to it and remains unchanged until every descriptor is gone and remote
  returns are drained.
- The existing 128-byte chunk page bitmap remains owner-only. It represents
  free ranges inside an isolated group; ordinary page-arena allocation cannot
  select those ranges.

Input dimensions and production ceilings:

- One group is exactly one ordinary geometry chunk and therefore contains at
  most 512 native pages.
- Current public medium requests use 9--256 pages. The underlying page-range
  mechanism remains bounded at 2--512 pages.
- An allocation start is any page offset 0--511. Local and remote returned-start maps
  therefore contain exactly eight 64-bit words.
- At most eight ordinary chunks belong to one owner arena. Every drain,
  selection, close, and abandonment pass is bounded by eight chunks and 512
  descriptors per chunk; it does not nest independent growing dimensions.
- Page IDs remain 32 bit, and address conversion occurs only after a validating
  refill established the configured window bound.

Common-path atomics, locks, OS calls, and payload accesses:

- Allocation performs classification, one remaining-page comparison, one
  external descriptor store, TLS cursor updates, and address arithmetic.
- Same-owner LIFO free rewinds the active cursor and retires the slot-range
  descriptor. A non-LIFO same-owner free sets one bit in owner-only metadata
  for bounded reconciliation at transition.
- Remote free performs one release atomic OR. It neither writes the local
  bitmap nor reads or writes payload.
- Descriptor/head metadata is never stored in a returned payload page.

Worst-case time and metadata/code-size budget:

- Active allocation and either free route are constant time.
- Transition scans at most eight chunk groups, eight returned words per group,
  and 512 descriptors per group.
- The TLS active range is eight bytes; it replaces rather than grows the
  current eight-byte exact-size fixed-stride span ticket.
- Per isolated 512-page/2-MiB-at-4-KiB group: 32 immutable head bytes, 64 local
  bytes, and 64 remote bytes. The existing 128-byte chunk bitmap and dense
  eight-byte page descriptors are reused. Added logical group metadata is 160
  bytes, about 0.0076% at 2 MiB, and payload decommit cannot remove it.
- Slot count and exact requested size are encoded in the single eight-byte
  slot-range descriptor. Continuation and unconsumed pages retain their
  external `RETAINED` state; no per-allocation head or descriptor-span write is on the
  repeated allocation path.
- Release `.text` and hot assembly are acceptance gates. The fixed-stride
  benchmark record remains as a historical comparison, but its implementation
  is no longer built or retained as a second mechanism.

Publication, failure atomicity, and rollback owner:

- Group preparation isolates an empty owned chunk, prepares every external
  metadata page, reserves the complete chunk, commits payload without touching
  it, records committed free descriptors, initializes group records, and
  publishes the immutable head last.
- The owner releases the active free pages into the isolated chunk bitmap
  only after group publication. Ordinary allocation still cannot observe them.
- A refill claims and validates one contiguous free range, then publishes TLS
  active state last. If the request cannot consume the prior tail, transition
  returns that tail to the isolated bitmap before choosing another range.
- A known-safe pre-publication failure removes isolation and restores only the
  chunk state acquired by that transaction. Uncertain payload or metadata
  mutation quarantines the complete chunk and preserves cleanup ownership.
- Retirement first clears matching active state, drains both return maps,
  reconstructs every returned range from its immutable start descriptor,
  proves that no live start remains, restores all start descriptors to
  retained state, removes the group head, clears isolation, and only then
  permits ordinary reuse or chunk retirement.

Focused correctness, scaling, assembly, and footprint evidence:

- Mixed-class sequences must consume one range without transition while their
  aggregate page count fits.
- Tests cover exact fit, a smaller non-fitting tail, range rollover, holes,
  local and remote return, duplicate start rejection, drain races, close,
  abandonment, and final remote return.
- Fake-VM tests fail every metadata and payload step and verify publication,
  rollback, and quarantine boundaries.
- An independent 512-page model checks randomized allocate/return/drain/refill
  sequences and the production ceiling.
- Google Benchmarks compare mixed 9--256-page sequences, exact-size batches,
  remote return/drain, and transition overflow with the fixed-span checkpoint
  and available system, jemalloc, and mimalloc libraries.
- GCC and Clang assembly acceptance requires one active capacity branch, no
  call/atomic/divide on allocation, and exactly one release RMW on remote free.
  Release reports include `.text`, TLS, metadata bytes, faults, RSS, and
  committed-versus-live pages.

## External slot-range descriptor

A valid C allocation pointer is the first byte of a native page. Its dense
descriptor therefore does not need to store its own page ID or an arena
pointer: the group anchor is the first page of the pointer's geometry chunk.
The slot-range descriptor uses one 64-bit value:

```text
kind
slot_count_minus_one      20 bits (shared encoding; medium permits 1--512)
requested_size_minus_one  32 bits (1--2^32 bytes)
committed/physical flags
reserved zero bits
```

The descriptor is written before the pointer is returned and stays immutable
while the allocation is live or return-pending. Application pointer handoff
orders its visibility to a remote freeing thread. The remote release OR and
owner acquire exchange order the descriptor read performed by drain. The
owner restores the start descriptor to `RETAINED` only after that exchange.

Interior pages contain no allocation header and need no per-allocation
descriptor mutation. Their existing retained descriptor remains external and
causes an invalid interior `free` to be rejected on validating paths.

## Active-slab transition

When `page_count > remaining_pages`, the out-of-line transition:

1. removes the old active range and releases its unused tail;
2. acquire-drains local and remote returned-start words;
3. validates each returned descriptor before restoring its exact page range to
   the isolated chunk bitmap;
4. selects a sufficiently long free range from an existing isolated chunk,
   preferring already occupied chunks before acquiring another;
5. if necessary, prepares one new isolated chunk transaction;
6. consumes the current request and publishes the remaining range as active.

No tail is silently discarded. Sparse holes remain eligible for a later
active range, so the same mechanism supports prospective physical-page
density policy without changing the allocation consumer. The reusable entry
points and the relationship to small and large are documented in
[slab.md](slab.md).
