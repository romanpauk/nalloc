# External extent head

Date: 2026-08-31

Status: compact lock-free lifetime/retention mechanism implemented and composed
with lazy metadata and payload VM; public routing remains

## Contract and representation

Every extent lifetime uses one external head addressed by its 32-bit
anchor page ID. The head is never stored in payload, and normal bookkeeping
never reads or writes payload bytes. It is a 32-byte pointer-free record:

| Field | Bytes | Purpose |
|---|---:|---|
| atomic state/generation/count word | 8 | exact lifetime ownership, ABA generation, and concurrent committed-prefix observation |
| requested size | 4 | exact live request through 1 GiB |
| committed prefix pages | 4 | retained physical state, possibly larger than the request |
| NUMA node | 2 | placement fact for later policy |
| alignment shift, extent class, flags | 3 | compact immutable live routing/state |
| reserved zero | 11 | explicit footprint and corruption check |

The atomic word uses bits 0--2 for state, 3--34 for the 32-bit generation, and
35--53 for the 0--262,144 committed-page prefix; bits 54--63 are canonical
zero. Nineteen bits are required because the inclusive maximum is `2^18`.
The count occupies formerly unused word bits, so the record, shadow mapping,
and metadata working set do not grow.

The record deliberately matches the existing 32-byte page-indexed run-shadow
stride. Extent anchors occupy the fixed extent partition while ordinary anchors occupy
the ordinary prefix, so a later extent-plane adapter can initialize complete
metadata pages with the correct record type without adding another virtual
region. It must not access a page initialized as the other C type. A 4-KiB
metadata page contains 128 records and corresponds to 128 payload pages; the
ordinary/extent boundary is 512-page chunk aligned, so record types never share
a metadata page at that boundary. A completely committed shadow would cost
0.78125% of its governed payload range, but extent anchors are chunk aligned and
only their exact metadata pages are committed lazily. One live anchor
therefore commits one 4-KiB head page: 1.5625% of the smallest 256-KiB usable
extent, or 0.195% of its 2-MiB virtual stride. The head itself is one 32-byte
record and adds no virtual reservation to the existing allocation-head shadow.

Although records are densely addressable, simultaneously live extent heads
cannot false-share: the smallest generated usable extent is 64 payload pages,
but every extent anchor is chunk aligned. Adjacent head records are therefore
512 payload-page IDs, or 16 KiB in the 32-byte shadow, apart. The atomic line is
explicitly shared by allocation and any freeing thread; it is not owner-local
small-allocation state.

## Lifecycle

```text
UNINITIALIZED or AVAILABLE
  -> INITIALIZING       extent claimant wins acquire-release CAS
  -> LIVE               release-publish after payload/descriptor success
  -> RETIRING           exactly one free wins acquire-release CAS
  -> AVAILABLE          release-publish retained/decommitted physical state

INITIALIZING or RETIRING
  -> QUARANTINED        uncertain VM or metadata outcome
```

`AVAILABLE` stores no live request. It may retain a contiguous committed prefix
and associated zero/huge-page/NUMA facts. `claim` acquire-claims the
record and returns that physical state only to the winner. The caller may reuse
it, grow it with an idempotent commit, or shrink/decommit it according to
policy. `LIVE.committed_pages` is therefore at least the requested page count,
not necessarily equal; retaining an older larger prefix avoids a mandatory
decommit/refault cycle.

Every state publication carries the committed-prefix count in the same atomic
word. `INITIALIZING` initially preserves the preceding available count and
`RETIRING` preserves the live count. Successful final publication replaces it
with the exact resulting count. VM-uncertain `INITIALIZING` or `RETIRING`
quarantine conservatively publishes the claimed extent-class capacity; quarantine
after a failed pool release preserves the already exact `AVAILABLE` count.
Stable canonical inspection requires the atomic count to equal the external
non-atomic fields. This deliberate duplication lets concurrent maintenance
observe physical retention without racing those fields.

Activation performs two atomic transitions: acquire-release claim to
`INITIALIZING`, then release publication of complete immutable fields as
`LIVE`. Exact rollback writes the proven physical outcome and release-publishes
`AVAILABLE`. Uncertain commit/decommit never guesses; it publishes
`QUARANTINED`, and the caller must keep the extent bit claimed.

Any contender may retire an extent. `begin_retire` loads `LIVE` and CASes it
to `RETIRING` before reading fields. This ordering is essential: losing frees
never read fields while a later generation may rewrite them. Corrupt live
fields cause the winning thread to quarantine the exact generation. There is
no remote queue or owner handoff.

The composed free transaction will retire descriptors and apply retention or
reclamation while the head remains `RETIRING`, release-publish the extent bit,
then publish the final physical state as `AVAILABLE`. A claimant racing that
small final window observes `RETIRING`, returns/skips the extent, and makes
system progress elsewhere; it never waits for the freeing thread. This avoids
publishing an available head before the authoritative extent release succeeds.

## Mechanism versus policy

The head validates extent class capacity, alignment compatibility, committed-prefix
bounds, flags, generation, and state. It does not choose:

- size-to-extent class or group cursors;
- how long committed pages are retained;
- when retained tails are decommitted;
- huge-page promotion/demotion;
- NUMA placement or migration;
- whether a transient `RETIRING` claim is retried immediately.

Those remain runtime/reclamation policy. The mechanism is O(1), allocation
free, lock-free when the platform's 64-bit atomics are lock-free, and contains
no OS call, stored pointer, payload access, tree, or hash lookup.

The count is carried by state transitions that already existed. It adds no
atomic operation, shared cache line, or malloc/free fast-path load. Head
publication uses release or acquire-release ordering; a retention observer uses
one acquire snapshot and reads no non-atomic head field. Exact claimants still
acquire the authoritative pool/head transition before reading the complete
physical record.

## Verification and measured mechanism cost

Focused GoogleTests freeze every public layout, initialize complete metadata
pages, preserve retained prefixes across smaller requests, model 20,000
deterministic fresh/retained lifetimes, prove one of sixteen concurrent frees
wins, verify release/acquire field visibility, quarantine generation exhaustion
and uncertain work, cover the maximum encodable prefix, and reject corruption
without publishing outputs. The complete 484-test development suite passes;
latest sanitizer and portability gates are recorded with the shared
observation checkpoint.

Seven-repetition Release medians on WSL2 AArch64 are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| fresh full head lifetime | 57.0 ns | 43.7 ns |
| retained full head lifetime | 57.5 ns | 43.3 ns |
| acquire live snapshot | 2.16 ns | 1.23 ns |

A full measured lifetime includes begin/publish activation and begin/finish
retirement: four atomic state transitions plus complete field validation. It
excludes extent claims, metadata-page preparation, descriptors, VM work,
payload faults, and public dispatch. The production object contributes
6,404/6,412 bytes in the GCC/Clang `size` text column after later `OWNED`
page-container composition. These absolute numbers must not be read as a
count-only delta from the original 2026-08-25 checkpoint. Commands and measured
results are in
[`benchmark-results/2026-08-31-extent-retention-observation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-extent-retention-observation-wsl2-aarch64.txt).

## Next boundary

The [extent-plane and cross-chunk descriptor checkpoint](extent-metadata.md) now
prepares every required metadata page before ordinary writes and retires a
uniform `EXTENT(anchor, flags)` range without touching payload. Full VM
composition is recorded in [page-slot.md](page-slot.md), with failure
injection at metadata and payload commit boundaries plus best-effort huge-page
advice.
