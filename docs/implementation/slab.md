# Slab mechanism

Status: production small plus variable-slot medium and large adapters
implemented; page containers use owner-local FIFO reuse, 2026-08-31

## Decision

A slab is a bounded collection of addressable payload slots. A slot can have an
object-size stride or a native-page stride. The
shared contract is:

```text
prepare backing, geometry, metadata, and routing
publish a compact consumer state last
consume slots with one representation-specific entry point
on exact exhaustion, transition out of line and prepare again
```

This is one mechanism contract and one source-level entry surface, not one
universal structure. A universal eight-word bitmap and range cursor in every
small slab would grow hot metadata. `slab.h` therefore provides
specialized entry points over the smallest representation that preserves the
same prepare/consume/transition lifecycle:

| Adapter | Slot shape | Active consume | Return protocol |
|---|---|---|---|
| Small | fixed-size object slots, at most 256 | pop one byte-sized cached ID or advance one contiguous sequence | owner cached/contiguous/backing bitmap; remote release OR |
| Medium | 1--512 contiguous page slots | compare requested slots with available slots, advance page-ID cursor | owner LIFO rewind or returned-start OR; remote release OR; descriptor supplies slot count |
| Large | 1--262144 contiguous page slots | align, compare requested slots with available slots, and advance a 32-bit page cursor | owner LIFO rewind or segmented returned-start OR; remote release OR; descriptor supplies slot count |

The large transition atomically claims one extent class extent as a backing container,
prepares its physical prefix and one returned-start segment per geometry chunk,
and publishes the container last. VM commitment reserves accessibility but
does not touch payload pages; application first touch still controls residency.
The owner then consumes exact variable slot ranges without another atomic,
descriptor transaction, VM call, or payload access beyond one slot-range store.
The former direct and fixed-slot allocation lifecycles are removed together.

Slab shadow lookup has one arithmetic anchor-to-record mapping primitive.
Untrusted and independent cold callers use a validating resolver that first proves
geometry bounds, metadata commitment, and a canonical head. Large rollover has
a stronger active boundary: one acquire-read of the container `OWNED`
marker proves that every segment and descriptor metadata page was initialized
before publication and remains accessible while the marker is selectable. It
therefore reuses the same arithmetic mapping for all segments instead of
walking the metadata commitment hierarchy for every record. It still validates
the immutable segment owner, generation, and shape before draining it.

## Change contract

Mechanism and policy owner:

- `slab` owns bounded single-slot and contiguous-slot consume/return entry
  points plus returned-start drain.
- The existing bitmap and atomic-slot-claim modules own their representations
  and memory ordering.
- Small, medium, and large adapters own object/page/extent geometry, backing
  acquisition, density, VM commitment, and retirement policy.

Mutation and cache-line ownership:

- A small, medium, or large owner exclusively writes its local record and
  compact TLS active state.
- Remote writers modify only the separately mapped 64-byte target remote
  record. Medium and each large 512-page segment may use all eight words; small
  admits at most four.
- Large backing-extent claims remain explicitly shared, but only the
  out-of-line preparation/retirement transaction touches their authoritative
  atomic words. They are not mixed with an owner-local allocation line.
- Immutable heads and dense descriptors are published only by lifecycle
  transitions and never live in payload pages.

Input dimensions and production ceilings:

- Small: 1--256 fixed slots, four local words, one 21-ID cache, and one
  contiguous sequence of at most 64 slots.
- Medium: 1--512 page slots, eight local and eight remote return words, and one
  isolated ordinary chunk. Production allocation policy currently routes
  9--256-page requests here, while the mechanism admits 1--512.
- Large: 1--262,144 page slots in one generated extent-class backing container. The
  default target is 16 MiB; a request may select a larger container through the
  1-GiB public ceiling. One 24-byte owner state holds the current cursor and
  container, FIFO reuse-queue head and tail, and live estimate. A transition
  inspects at most four queued containers before acquiring another.
- One owner arena contains at most eight ordinary chunks. A medium transition
  scans at most eight groups, eight return words per group, and 512 dense
  descriptors per group. These are bounded phases, not nested independently
  growing collections.

Common-path atomics, locks, OS calls, and payload accesses:

- Small local allocate/free: no atomic, lock, OS call, or payload access.
- Medium local allocation: one capacity branch, TLS cursor mutation, one
  external descriptor store, and address arithmetic. Same-owner LIFO free
  rewinds the cursor; a non-LIFO return performs one ordinary metadata OR.
- Small/medium remote free: exactly one release atomic OR and no payload
  access.
- Large local allocation advances the active page-slot cursor and publishes one
  external slot-range descriptor. Same-owner LIFO free rewinds the cursor and
  retires that descriptor; non-LIFO free sets one external returned-start bit.
  Neither uses an atomic, lock, OS call, or payload access. Remote large free is
  one release atomic OR into the start segment's isolated remote line.
- Shared extent claims, payload VM work, descriptor publication, inactive-list
  search, and retirement stay in out-of-line large transitions.

Worst-case time and metadata/code-size budget:

- Every consume/return entry point is constant time. Variable-slot drain
  inspects exactly eight authoritative remote words and performs an acquire
  exchange only for a word observed nonzero, plus work proportional to bounded
  returned starts. Active large allocation performs bounded cursor arithmetic
  and one descriptor store. A large transition drains at most 512 segment
  records per ceiling-size container and inspects at most four inactive
  containers before preparation.
- Large rollover performs one validating/acquire marker resolution per candidate,
  then `O(segment count + returned starts)` arithmetic shadow lookups. It does
  not repeat commitment-tree traversal per segment or returned descriptor.
- A medium group adds one 32-byte immutable head, one 64-byte owner line, and
  one 64-byte remote line per governed chunk: 160 bytes per 2 MiB at 4 KiB
  pages, or about 0.0076%. It reuses the existing 128-byte page bitmap and
  dense eight-byte page descriptors.
- TLS contains one eight-byte medium cursor and one 24-byte page-container
  record. Each 512-page large segment adds one 32-byte immutable slab head, one
  64-byte owner line, and one 64-byte remote line; each container adds one
  isolated 64-byte owner-policy record. Large physical heads and dense
  descriptors reuse the existing shadow formats. No payload decommit removes
  this metadata.
- The shared facade is inline and must not clone slow policy. Optimized GCC and
  Clang `.text` and assembly reports gate acceptance.

Publication, failure atomicity, and rollback owner:

- Small retains its existing descriptor-last slab creation transaction.
- Medium isolates an empty owned chunk, claims it, prepares all descriptor and
  head/local/remote metadata, commits the payload, marks every page retained,
  publishes the immutable slab head, optionally advises the fully
  committed isolated chunk for huge pages, and only then returns page ranges to
  the isolated bitmap. Its TLS cursor is published after selecting a range.
- Known-safe medium preparation failure releases only that transaction's claim
  and isolation. Uncertain metadata or payload mutation quarantines the whole
  chunk. The isolated bit is included in the immutable owner manifest so
  abandonment/adoption cannot route the group through ordinary allocation.
- Medium retirement removes the active tail, acquire-drains returned starts,
  restores slot-range descriptors and bitmap ranges, proves the full group
  empty, removes the head, then clears isolation.
- Large claims one generated extent-class extent as a container. One transaction
  prepares its retained physical prefix, commits only a missing suffix,
  publishes every segment head/local/remote record, initializes the isolated
  container policy, then release-publishes an `OWNED` marker before exposing
  the active range. Failure releases only state whose metadata/VM outcome is
  known safe; uncertain containers are quarantined. Owner close or an exclusive
  reaper drains exact returned starts, proves the container empty, removes the
  segment heads, returns the extent claim, and preserves physical-prefix facts.
- The published marker is also the accessibility lifetime boundary for direct
  rollover mapping. Segment and descriptor metadata cannot be decommitted or
  repurposed until every selectable marker/reference has been removed.

Focused correctness, scaling, assembly, and footprint evidence:

- `slab_test.cpp` covers zero-state exhaustion, fixed and variable
  consume, all eight return words, duplicate/overlap/out-of-shape reporting,
  and concurrent remote-return/drain races.
- `slab_plane_test.cpp` covers external mapping, head-last publication,
  validating resolution, equality with the arithmetic active mapping, busy
  restore, and invalid inputs.
- Page-arena tests prove isolated chunks are invisible to ordinary selection,
  require empty restore, and receive huge-page advice only after full commit.
- Integrated medium tests cover mixed slot counts in one slab, local/remote
  return, protected payload, close, abandonment/adoption, statistics, VM
  failure, and fallback. Integrated large tests cover mixed exact slot counts,
  protected-payload remote return/drain, active-tail consumption until
  exhaustion, bounded inactive-container reuse, close, abandonment/reaping,
  statistics, alignment, exact-base rejection, duplicate return, owner LIFO
  reuse, and non-LIFO fallback without an incorrect rewind.
- Optimized GCC microbenchmarks, hot assembly, and current DSO `.text` are
  recorded in
  [`benchmark-results/2026-08-26-unit-slab-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-unit-slab-consolidation-wsl2-aarch64.txt).
  The former fixed-slot active large GCC/Clang assembly, footprint, and narrow
  public comparison are historical and recorded in
  [`benchmark-results/2026-08-26-prepared-large-unit-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-26-prepared-large-unit-slab-wsl2-aarch64.txt).
  Current variable-large GCC Release footprint and assembly observations are
  in
  [`benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt).
  The owner-LIFO free comparison and footprint delta are in
  [`benchmark-results/2026-08-28-large-lifo-rewind-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-lifo-rewind-wsl2-aarch64.txt).
  The subsequent active-mapping rollover A/B, instruction/branch counts,
  corruption test, and footprint delta are in
  [`benchmark-results/2026-08-28-large-rollover-mapping-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-rollover-mapping-wsl2-aarch64.txt).
  The compact direct-output drain, advisory empty-word gate, exact counter A/B,
  assembly, and footprint evidence are in
  [`benchmark-results/2026-08-28-unit-slab-drain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-unit-slab-drain-wsl2-aarch64.txt).
  Allocator-wide comparison, faults, RSS, remote contention, and metadata
  working-set evidence remain acceptance work. Until those are recorded,
  allocator-wide performance remains a hypothesis.

## Memory-order argument

A remote small, medium, or large return performs `fetch_or(release)` on one
isolated word. Variable-slot drain first performs an advisory relaxed load. A
zero observation leaves a racing or not-yet-observed OR in the authoritative
word and conservatively defers reclamation. A nonzero observation is detached
with `exchange(0, acquire)`. Atomic modification order places a racing OR in the
detached result or in the next drain. The acquire observes descriptor
publication and user handoff ordered before the release. No relaxed observation
authorizes reuse or retirement. The large marker is release-published after
segment/descriptor initialization and acquire-read before direct rollover
mapping; no record can be removed while that marker remains selectable. Large
backing-extent claim uses acquire on successful compare-exchange
so prior release of an extent is visible before preparation; removal of all
slot-range descriptors and segment heads precedes the extent release OR.
Summary bits are advisory and relaxed, while authoritative words prevent
duplicate claims.
