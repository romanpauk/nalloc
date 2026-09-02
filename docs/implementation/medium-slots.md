# Unified variable page-slot slabs

Status: production medium and large policy routes share one variable-slot
mechanism; retired ordinary-chunk medium engine removed, 2026-08-29

## Decision

Every allocation larger than the 32 KiB small-class ceiling consumes a
contiguous range of native-page slots from the same owner-local active
container. “Medium” and “large” remain policy classifications only: they select
the target size for the next container transition. They do not select different
allocation, free, resolver, or reclamation mechanisms.

```text
small-size sentinel
  -> page count
  -> shared active cursor
  -> alignment/capacity check
  -> cursor advance
  -> external slot-range descriptor
  -> payload address
```

The zero-filled active record is exhausted. First use therefore performs the
same failed consume attempt as any later exhaustion and enters one out-of-line
transition. There is no registration branch or medium/large branch before the
active attempt in `nalloc_malloc`.

The default policy asks for a 2 MiB container after a medium-route exhaustion
and a 16 MiB container after a large-route exhaustion. The separate generated
1 MiB ceiling classifies requests as medium versus large; it is not the backing
container target. The mechanism takes the target as transition input and raises
it to the request size when necessary.
Generated extent classes round the target to an available container geometry. An
already active larger container may serve either policy route without another
transition.

## Change contract

Mechanism and policy owner:

- `page_slot.c` is currently the single variable page-slot mechanism. Its
  name is historical; medium dispatch no longer owns a second runtime.
- Allocation policy owns the 32 KiB small boundary, the 1 MiB medium request
  ceiling, and the independently tuned 2 MiB medium transition target.
- Generated extent class and extent-pool code owns lock-free whole-container claims.
- Density/reclamation policy owns future target tuning, sparse-container
  retirement, retention, and discard. None changes active consumption.

Mutation and cache-line ownership:

- One owner thread exclusively writes the 24-byte TLS variable-slot record.
- The cursor, container reference, reuse head/tail, and live count are
  owner-only.
- An inactive container has one 64-byte owner-policy record in the external
  local plane. It contains the candidate link and at most six coalesced free
  ranges. Candidate links and ranges never reside in payload.
- Each 2 MiB segment has a 32-byte immutable head, a separate 64-byte
  owner-return bitmap, and a separate 64-byte atomic remote-return bitmap.
- Remote writers modify only the remote bitmap. They never modify the active
  cursor, owner bitmap, candidate links, or payload.

Input dimensions and ceilings:

- Native pages are slots. A request uses 1 through 262,144 slots under the
  current 1 GiB public ceiling.
- One segment covers at most 512 page slots. A container publishes one segment
  head/bitmap triple per 512-slot geometry chunk.
- A slot-range descriptor encodes a 20-bit page count and 32-bit requested
  size. Page IDs and active/container references remain 32 bit.
- Candidate inspection is bounded at four inactive containers per transition.
  Deactivation appends at the reuse tail, inspection removes from the head, and
  misses append at the tail, so a wide allocation batch cannot hide older
  reusable containers behind the containers it just consumed.
- Container sizes come from 25 generated extent classes spanning 256 KiB through 1 GiB.
- Returned-range insertion, coalescing, and best-fit selection inspect at most
  six owner-only records. Overflow remains one bounded flag and never allocates
  auxiliary metadata.

Common-path cost:

- Allocation: one exhausted-container branch, alignment arithmetic only when
  alignment exceeds one page, one alignment/capacity branch, owner-local
  cursor/live updates, one external descriptor publication, and address
  arithmetic. A nonzero alignment skip is a transition signal rather than
  discarded capacity.
- Same-owner LIFO free: descriptor route, cursor rewind, live-count decrement,
  and descriptor retirement. No atomic or payload access.
- Same-owner non-LIFO free: one owner-only returned-start bit. No atomic or
  payload access.
- Remote free: one release atomic OR in the isolated remote line. No payload
  access.
- No common path performs a lock, OS call, global mutation, hash/tree lookup,
  or structural revalidation.

Worst-case transition and storage cost:

- One transition deactivates at most one current container and inspects at most
  four inactive candidates before claiming another generated extent-class extent.
- Draining an inspected container visits its bounded segment count and only
  set returned-start bits; exact lengths come from immutable external start
  descriptors.
- Miss requeue touches at most four owner-policy records and the queue tail. It
  does not enlarge the scan budget.
- Each drained returned start contributes one exact descriptor-derived range.
  The owner cache coalesces adjacency and retains the six largest ranges on
  overflow. Selection is O(6); complete empty recovery is O(1).
- The shared variable-slot state is 24 bytes. Its four-byte tail consumes the
  former end padding: `nalloc_thread` remains 448 bytes and allocator TLS remains
  472 bytes.
- Per governed 2 MiB segment, logical slot metadata is 160 bytes plus existing
  dense eight-byte page descriptors. An inactive container adds one 64-byte
  owner-policy record in an otherwise unused local-plane record.
- Payload decommit cannot remove any of this metadata.

Publication, failure atomicity, and rollback:

- Transition claims one authoritative extent class bit, prepares every required
  external metadata page, commits the retained payload prefix/growth, prepares
  segment records, initializes the owner policy, and publishes the owned head
  last.
- The active record is published only after complete container publication.
- Known pre-publication failure returns only the extent claimed by that
  transaction. Uncertain metadata or VM state quarantines the exact container
  and preserves cleanup ownership.
- Deactivation copies the owner live state into the external policy record,
  coalesces the unused cursor suffix, and then links the container into the
  candidate set.
- Owner acquire-drain orders descriptor reads after remote release ORs. A racing
  return is observed by the current exchange or remains authoritative for the
  next drain.
- Empty reconciliation restores all segment records and retires the owned head
  before returning the authoritative extent class claim.

## Why the ordinary-chunk medium engine was removed

The retired engine prepared one isolated 2 MiB ordinary chunk, released every
unusable tail, drained all owned isolated chunks, reconstructed returned page
ranges into an owner page bitmap, searched that bitmap, and prepared another
chunk when no range fit. In the preload mixed-medium FIFO case this cost about
1,772 ns per allocation/free pair, versus about 399 ns for jemalloc in the same
short Release session.

Routing the same requests through the existing 16 MiB variable-slot container
reduced the nalloc result to about 22 ns/pair, but retained roughly 51 MiB for a
4 MiB mixed-lifetime live set. Target sweeps separated mechanism from policy:

| transition target | medium FIFO ns/pair | mixed-lifetime ns/pair | mixed-lifetime RSS |
|---:|---:|---:|---:|
| 16 MiB | 22 | 369 | 51 MiB |
| 4 MiB | 44 | 450 | 14 MiB |
| 2 MiB, after fair rotation | 37 | 324 | 14 MiB |
| 1 MiB | 73 | 387 | 10.8 MiB |

These are short, battery-powered WSL2 AArch64 diagnostics, not stable
allocator-wide rankings. They establish the direction and make the RSS
tradeoff visible. The 512 KiB experiment exhausted the current bounded
candidate policy under the mixed-lifetime shape and was rejected.

The 2 MiB pre-fix experiment also exposed candidate starvation: four unsuitable
containers were removed and immediately prepended, causing every later search
to inspect the same prefix while reusable containers behind it starved. The
fair-rotation rule bounds each transition exactly as before while guaranteeing
that repeated misses advance through a static owner candidate set. A later
wide-FIFO workload showed that continuously reintroducing the just-consumed
container could still keep older empty containers outside the four-entry
window. The current head/tail FIFO queue supersedes that ordering heuristic.

Raw evidence:

- `benchmark-results/2026-08-29-regime-current-diagnostic-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-unified-variable-slot-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-variable-slot-4m-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-variable-slot-2m-mixed-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-variable-slot-2m-rotation-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-variable-slot-1m-rotation-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-variable-slot-512k-rotation-experiment-wsl2-aarch64.txt`
- `benchmark-results/2026-08-29-unified-variable-slot-current-wsl2-aarch64.txt`
- `benchmark-results/2026-08-31-medium-128k-fifo-queue-comparison-wsl2-aarch64.txt`
- `benchmark-results/2026-08-31-portable-variable-fifo-queue-wsl2-aarch64.txt`

The final three-repetition bounded run measured medians of 72.585 ns/pair for
medium mixed FIFO versus jemalloc's 212.290, 254.206 ns/pair for mixed-lifetime
runs versus jemalloc's 355.621, and 57.421 ns/pair for 2 MiB/batch-4 versus
jemalloc's 178.790. Mixed-lifetime RSS remained about 10.8 MiB for 4.06 MiB
live, versus jemalloc's roughly 6.8 MiB. Remote 32 KiB remained noisy and close
(nalloc 230.543, jemalloc 202.111); that exact size is the upper small class,
not a variable-page allocation. These short results validate the mechanism
change while leaving density/RSS policy as explicit next work.

The next density checkpoint retains returned non-LIFO page ranges in the
existing policy line and publishes a best-fit range only when the active cursor
exhausts. In a five-repetition Release comparison, nalloc's mixed-lifetime-run
median is 241.766 ns/pair and its pre-timed RSS delta is 5,468 KiB for 3,968 KiB
live. The prior no-hole-reuse run recorded 292.752 ns/pair and 9,484 KiB under
the same pair budget; the RSS delta falls 42.3%. Jemalloc records 375.845
ns/pair and 4,500 KiB in the new session. The range cache adds no metadata or
TLS bytes; optimized DSO `.text` grows by 960 bytes. See
`benchmark-results/2026-08-29-returned-range-failure-atomic-final-wsl2-aarch64.txt`.

The optimized shared object changed from the preceding upper-small checkpoint
as follows:

| metric | before | unified | delta |
|---|---:|---:|---:|
| `.text` | 97,244 B | 91,100 B | -6,144 B |
| `.tbss` | 480 B | 472 B | -8 B |
| `.bss` | 1,224 B | 1,160 B | -64 B |
| public `malloc` | 660 B | 468 B | -192 B |
| public `free` | 164 B | 164 B | 0 B |

GCC AArch64 Release assembly confirms that public non-small `malloc` performs
one 1 GiB bounds check followed by the shared active-reference/capacity attempt;
there is no medium/large branch, lock, atomic, OS call, or payload access on the
hit. The common transition remains out of line.

## Acceptance evidence

- GoogleTests cover medium-policy and large-policy consumption through the
  shared active cursor, same-owner LIFO rewind, remote return with protected
  payload, returned-range reuse/coalescing/best-fit/overflow,
  corrupt-cache rejection, a deterministic randomized bounded-range model,
  close/abandon/reap, mixed statistics, candidate-prefix fairness, wide FIFO
  reuse, and failure-atomic rejection of a nonterminal recorded tail.
- The fairness and wide-FIFO tests place reusable empty containers behind more
  unsuitable live containers than one scan may inspect and prove bounded
  repeated transitions select old returned capacity without current-round
  growth.
- Queue records are owner-only while remote bitmaps are shared. The current
  complete dev, ASan/UBSan, and TSan suites pass, as do dependency-aware
  clang-tidy, clang-format, dependency-free Release, MinGW x64, GCC/Clang
  assembly, and exact `.text`/TLS gates. Exact counts and commands are in
  [`2026-08-31-variable-fifo-queue-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-fifo-queue-acceptance-wsl2-aarch64.txt).
- The later powered sparse/sustained matrix selects a 2 MiB backing target;
  adjacent targets and the independent 1 MiB request cutover remain
  benchmarkable policy rather than mechanism constants.

The reusable fixed/variable slab primitives remain documented in
[slab.md](slab.md). Historical ordinary-page medium transactions remain only in
the explicitly retired `medium-runtime.md` and `abandoned-medium.md` records.
