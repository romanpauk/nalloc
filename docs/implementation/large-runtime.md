# Variable-run large runtime

Date: 2026-08-28

Status: production variable-run container path implemented; former fixed-cell
prepared-large and direct one-allocation extent paths removed; same-owner LIFO
return rewinds the active cursor

## Boundary and owner

`nalloc_large_runtime` is a 24-byte read-only composer over fixed geometry, the
lock-free large backing pool, and the VM backend. It does not own request policy
or thread state. `nalloc_large_run_active` is the sole hot large-allocation
state and is exactly 20 bytes:

```text
prepared run cursor       8 bytes  next page ID + remaining pages
active container ref      4 bytes  biased page ID; zero means exhausted
candidate head ref        4 bytes  owner-only inactive-container chain
live-start count          4 bytes  owner estimate until the next drain
```

The registered thread exclusively mutates this record. A zeroed record is a
valid exhausted epoch, so first use and ordinary exhaustion fail the same
prepared attempt and enter the same out-of-line transition.

Generated large zones are not allocation size classes. They are a cold,
lock-free source of aligned backing containers. A normal refill asks for
`max(request, 16 MiB)`; a larger request receives one correspondingly larger
container through the 1-GiB production ceiling. The request itself consumes
only its exact page-rounded run.

The former fixed-cell per-zone TLS table, kind-2 fixed large descriptor
route, and direct `LARGE` lifecycle are not production fallbacks. Their
runtime APIs, dispatch branches, tests, and benchmark were removed together.
The retained large-head/zone/pool mechanisms now describe and claim backing
containers only.

## Payload and shadow layout

Payload containers contain only user bytes. No header, link, bitmap, requested
size, owner pointer, or free-list node is stored in a payload page.

Each live allocation has one eight-byte `PREPARED_RUN` descriptor at its start
page in the dense descriptor shadow. It stores:

```text
kind                       4 bits
page_count - 1            20 bits  1..262144 pages
requested_size - 1        32 bits  1..2^32 bytes
committed/zero flags       2 bits
reserved                   6 bits
```

Interior pages remain `RETAINED`; exact-base lookup therefore rejects
interior pointers without a payload access. Pointer-to-descriptor lookup is
fixed-geometry arithmetic.

A container is divided into at most 512 geometry segments of at most 512
native pages each. Every segment uses the reusable unit-slab shadow planes:

```text
immutable segment head    32 bytes  owner, generation, cell/page count
owner-local returns       64 bytes  512 returned-start bits
shared remote returns     64 bytes  512 atomic returned-start bits
```

Only allocation start pages are returned. A run may cross segment boundaries;
its start segment owns its return bit and its start descriptor supplies the
complete length. One owner-only 64-byte container-policy record holds the
inactive cursor, live estimate, generation, and candidate link. It lives at a
separate local-shadow record that remote writers cannot select.

At 4-KiB pages, the segment state is 160 bytes per 2 MiB, about 0.0076%, in
addition to the geometry-wide eight-byte page descriptor cost of about 0.195%.
At the 1-GiB ceiling there are at most 512 segment records, or 80 KiB, plus one
64-byte policy record and the existing large head. Payload decommit cannot
remove any of this metadata.

## Prepare, consume, transition

The mechanism is the same prepared-run consumer used by medium allocation:
preparation publishes a bounded `(next_page, remaining_pages)` range; the
owner repeatedly consumes exact page runs; insufficient remaining capacity is
the only normal transition signal.

The normal large allocation path is:

```text
load biased active-container ref
derive current page address
if over-aligned, compute skipped whole pages
compare skipped + requested pages with remaining
advance next page and remaining
increment owner-local live estimate
store one PREPARED_RUN start descriptor
reconstruct payload address
return
```

For ordinary page alignment the adjustment is zero. A hit performs no atomic
operation, lock, global mutation, search, VM operation, structural validation,
or payload access. Per-request size classification and the one descriptor store
remain necessary allocation work; already prepared geometry and ownership are
not revalidated.

A same-owner free compares the exact described run end with the already
prepared cursor. If it is the most recent allocation, the owner rewinds the
cursor, restores its exact page count, decrements the owner-local live estimate,
and retires the external start descriptor. This is constant-time stack reuse;
the next allocation consumes already prepared data without a refill or bitmap
repair. It adds no shared access to allocation and no atomic, lock, OS call, or
payload access to free.

Older local and all remote returns deliberately do not refill holes in the
active cursor. The owner continues consuming already checked tail space until
it no longer fits the next request. This preserves the repository-wide rule
that prepared data is consumed without checking repair state after every
operation.

On exhaustion, the noinline transition:

1. deactivates the current container into its owner-only policy record;
2. inspects at most four inactive candidates;
3. validates and acquire-reads each candidate's `PREPARED` marker once;
4. derives segment records by fixed arithmetic, validates their immutable
   owner/generation/shape, and acquire-drains remote-return state;
5. derives returned start descriptors by fixed arithmetic, validates their
   canonical run shape, retires them, and updates the cold live estimate;
6. resets a container to its full range only when its live count reaches zero;
7. selects a candidate whose remaining tail fits, or prepares another backing
   container; and
8. consumes the triggering request before publishing the new active epoch.

The marker acquire is the prepared mapping boundary. Marker publication occurs
only after every governed segment and descriptor metadata page is committed and
initialized, and retirement removes selectable references before those records
can be restored or decommitted. Consequently rollover does not repeat
commitment-tree validation for every segment or returned start. This is not a
second mapping implementation: checked external callers prove the same geometry
locations through the checked metadata boundary, while the marker-prepared
traversal uses the sole unchecked arithmetic primitive directly. Corrupt owner,
generation, cell count, bitmap shape, or descriptor state still quarantines the
container.

A nonempty sparse container is drain-only. It does not allocate into holes.
This is deliberate prospective density policy: new allocations go to dense
prepared tails, while sparse old containers receive no new allocations and can
naturally become empty. The candidate scan ceiling is four; skipped live
containers are relinked without a global scan.

## Container preparation transaction

One transaction owns claim, metadata preparation, VM commitment, publication,
and rollback:

1. map the target container size/alignment to a generated zone;
2. atomically claim one complete zone extent;
3. prepare the external large head and every descriptor metadata page;
4. begin the large-head activation generation;
5. validate retained descriptor state;
6. commit only a missing inaccessible payload suffix;
7. optionally advise complete huge-page-aligned interior ranges;
8. mark the full container descriptor range `RETAINED`;
9. prepare and publish every segment head/local/remote record;
10. initialize the owner-only container policy; and
11. release-publish one `PREPARED(owner, first_segment, zone)` marker before
    publishing the TLS active range.

VM commit changes accessibility but does not touch payload bytes, so application
first touch continues to determine residency and NUMA placement. Huge-page
advice is opportunistic: inability to advise does not fail allocation and no
huge-page assumption enters pointer arithmetic.

Failure before marker publication releases only the claim and state known to
belong to that transaction. An uncertain commit, partial metadata publication,
failed terminal head transition, or failed claim release quarantines the exact
container and keeps it unavailable. The caller's output is unchanged until the
triggering allocation has been published successfully. Decommit is not used as
fallible rollback.

## Free and memory ordering

Same-owner free performs deterministic pointer-to-descriptor routing. An exact
most-recent match rewinds only the owner's active cursor/live count and stores
`RETAINED` to the external start descriptor. Otherwise it performs one ordinary
OR in the owner-local returned-start line; that fallback does not decrement the
live estimate because the later drain owns reconciliation.

Cross-owner free performs one atomic `fetch_or(release)` in the isolated remote
line. It modifies neither the owner's TLS state nor the owner-local return line.
It performs no payload access, lock, OS operation, candidate-list mutation, or
large-pool mutation.

The owner inspects each remote word with a relaxed atomic load. Zero is only an
advisory skip: a racing or not-yet-observed release OR remains authoritative for
the next drain, while the unchanged live estimate prevents false retirement. A
nonzero word is detached with `exchange(0, acquire)`. Atomic modification order
places a racing release OR either in the detached word or in the next drain, so
a valid return cannot be lost. The acquire observes descriptor publication and
pointer-handoff effects sequenced before the release. The container marker's
acquire read separately synchronizes with its release publication and
establishes accessibility of the immutable segment and descriptor records used
by rollover. No sequentially consistent operation is used.

Checked free additionally proves fixed-geometry bounds, exact page base,
canonical run-start descriptor, large-partition membership, segment generation,
start-cell bounds, and that the selected return bit was previously clear.
Unchecked free relies on the live-pointer C allocation contract and consumes
the already published route.

## Close, abandonment, and retirement

Before normal close or thread abandonment clears TLS, the owner deactivates its
active container and reconciles every marker carrying its owner token. This
publishes the active cursor and live estimate to external policy metadata before
the thread record can disappear.

An exclusive owner or abandoned-owner reaper scans the bounded large partition,
acquire-reads matching `PREPARED` markers, drains every segment, and retires
each returned exact run descriptor. Live containers are rebuilt into an
owner-only candidate chain and keep the owner domain live/abandoned. An empty
container is retired in this order:

1. transition the marker from `PREPARED` to `RETIRING`;
2. prove every local/remote return lane empty and remove every segment head;
3. preserve committed/huge-page physical facts in the large head;
4. finish the head as `AVAILABLE`;
5. atomically release the backing extent claim; and
6. clear the owner-only policy record.

No allocator transition waits for or polls a paused owner. A racing remote free
is either observed by the current drain or leaves a bit that prevents a false
empty proof on the next lifecycle pass.

## Mechanism versus policy

Stable mechanisms:

- generated-zone extent claim/release;
- retained-prefix VM preparation;
- prepared-run cursor and exact run-start descriptor;
- fixed-geometry segment routing;
- unit-slab local/remote returned-start bitmaps;
- large-head marker publication;
- owner reconciliation and empty retirement.

Replaceable policy:

- 16-MiB default container target;
- candidate scan budget of four;
- whether nonempty sparse containers remain drain-only;
- empty-container retention versus immediate claim release;
- decommit/discard thresholds;
- huge-page preference threshold;
- NUMA placement;
- large request ceiling.

Changing policy must not add validation, shared mutation, or remote-state reads
to the prepared consume epoch.

## Evidence and remaining gates

Focused GoogleTests cover compact layout, mixed exact run sizes in one
container, cross-segment runs, over-alignment, exact-base and duplicate-return
rejection, protected-payload remote return, exhaustion-triggered drain/reuse,
owner reconciliation, thread abandonment/reaping, and cold statistics.

The production large-runtime source was reduced from 1,800 to 928 lines when
the fixed-cell/direct implementation was removed. This is structural evidence,
not a binary-size result. Current GCC Release evidence records 97,084 DSO
`.text` bytes, 480 TLS bytes, a 660-byte public `malloc` body, and a call-free
ordinary-alignment large hit. Clang records 106,844 DSO `.text` bytes and a
476-byte `malloc`. The compile-time native-page specialization
removed 72 bytes from `malloc` without changing the dynamic aligned path. The
retired fixed-head/descriptor/router slice had no production caller after this
consolidation; deleting it removed another 992 DSO `.text` bytes while
preserving the small allocator's fixed bitmap consume/return adapter. Focused
ASan/UBSan and TSan, dependency-free GCC, MinGW x64, clang-format, and
dependency-aware clang-tidy gates pass; complete sanitizer suites remain. The
Release benchmark target contains a prepared variable-run batch benchmark;
allocator-wide
system/jemalloc/mimalloc/TCMalloc comparisons and RSS/fault/TLB measurements
remain required before making a performance claim. Commands, environment, raw
footprint, assembly observations, and limitations are in
[`2026-08-27-variable-large-consolidation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-27-variable-large-consolidation-wsl2-aarch64.txt).
The subsequent owner-LIFO checkpoint adds no metadata, leaves the 660-byte GCC
and 476-byte Clang `malloc` bodies unchanged, and grows DSO `.text` by 64/96
bytes to 97,148/106,940 bytes. In short pinned batch-one runs, its 1-MiB+1
median is 10.58 ns/pair and its 2-MiB median is 10.50 ns/pair, versus
216.08/160.00 ns before rewind in the initial single diagnostic. These narrow
results establish the mechanism cost, not allocator-wide performance. Raw
commands, repetitions, and limitations are in
[`2026-08-28-large-lifo-rewind-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-lifo-rewind-wsl2-aarch64.txt).
The prepared-mapping rollover checkpoint then replaces per-segment and
per-return commitment-tree traversal with one marker acquire plus arithmetic
mapping. An exact same-build A/B for a batch-16 rollover workload reduces
retired instructions by 60.3% and branches by 68.3%; elapsed time improved by
roughly 40% in the paired samples but remained host-frequency-sensitive.
It adds no metadata, leaves GCC/Clang `malloc`, `free`, and TLS sizes unchanged,
and changes DSO `.text` by +96/+128 bytes. Raw counters, commands, environment,
and limitations are in
[`2026-08-28-large-rollover-mapping-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-large-rollover-mapping-wsl2-aarch64.txt).
The next unit-slab drain checkpoint writes detached words directly into caller
storage, removes redundant drain popcounts, performs shape validation once, and
skips acquire exchange for an advisory-zero remote word. Relative to the
prepared-mapping checkpoint, the exact workload retires 30.3% fewer instructions
and 28.8% fewer branches; the integrated batch-16 median falls from 1,060 to 635
ns. It adds no metadata or DSO `.text` and leaves public hot bodies unchanged.
Raw intermediate/final counters, remote-heavy measurements, assembly, and
limitations are in
[`2026-08-28-unit-slab-drain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-28-unit-slab-drain-wsl2-aarch64.txt).
