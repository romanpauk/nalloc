# External payload commitment state

Date: 2026-08-25

Status: slab, prepared-medium, and retained-page mechanism implemented;
exact-page-run wording retired, 2026-08-26

## Boundary and representation

Payload commitment is recorded in the existing dense descriptor shadow. It is
not stored in payload, the owner-local page bitmap, or a new geometry region.
The canonical free-page encodings are:

```text
UNUSED       logically free; inaccessible or fresh-zero on commit
RETAINED     logically free; committed and immediately reusable
QUARANTINED  not selectable; accessibility is uncertain
```

`UNUSED` remains canonical zero, so a newly committed descriptor page describes
fresh payload without initialization beyond zero-fill. `RETAINED` and
`QUARANTINED` use two of the spare four-bit kind values and require no fields.
A live `SLAB` descriptor carries `COMMITTED`. A prepared medium run has one
`PREPARED_RUN` start descriptor carrying its page count, request size, and
commit flags; the immutable unit-slab head independently records that the whole
isolated chunk was committed before publication.

This costs zero new metadata bytes. The dense baseline remains eight bytes per
payload page (4 KiB per 512-page chunk), and guarded geometry remains thirteen
regions. The alternative one-bit-per-page physical-state shadow would have cost
0.00305% of governed payload plus another guarded region and commit hierarchy;
the descriptor already has the required lifetime and arithmetic mapping, so
that separation bought no correctness or cache-line benefit at this boundary.

## Owner-local transaction

The page-arena owner is the sole writer of a span's free/live descriptor
records. Ordinary owner-local page bits first reserve a nonoverlapping span.
Only then may the cold transaction prepare the descriptor page and scan at most
512 records:

```text
all UNUSED                 -> FRESH
all RETAINED               -> RETAINED
UNUSED plus RETAINED       -> MIXED
anything else              -> terminal mismatch
```

An all-retained allocation skips payload `commit`. Fresh or mixed allocation
commits the complete contiguous span once. The VM contract makes same-range
commit idempotent, so already committed members of a mixed span preserve their
bytes while fresh members become accessible and zero. `ZEROED` is published
only for all-fresh spans.

After successful VM work, one complete immutable live descriptor value replaces
the free records. Retirement validates the entire live span before mutation,
then replaces it with `RETAINED` before returning logical page bits. If page-bit
return unexpectedly fails, live descriptor publication over the retained span
restores the prior state. This order never exposes selectable pages without a
matching free descriptor state.

Slab creation uses the full-span transaction. Prepared medium first commits and
marks an entire isolated unit slab retained; individual allocations then write
only their start descriptor and reserve page bits. Small object allocation,
local free, remote free, and remote drain remain payload-free.

## Failure and future reclamation

Descriptor preparation precedes payload VM work. A skipped or retryable
metadata transaction can release its known-safe logical reservation. An
uncertain descriptor commit retains the exact logical bits because the target
records cannot safely be accessed.

If payload commit fails, its platform contract does not promise the range was
unchanged. The owner therefore keeps the exact page bits reserved and replaces
the complete free descriptor span with `QUARANTINED`. No later slab, medium run,
chunk retirement, or owner recovery can select it as retained storage. The
operation performs no payload read or write.

Logical free deliberately performs no discard/decommit. Future reclamation must
use the inverse transaction:

1. remove a retained span from logical selection;
2. issue discard/decommit outside allocation/free;
3. publish `UNUSED` only after successful eager decommit;
4. retain/quarantine the exact reservation after uncertain failure.

Decommitting a selectable `RETAINED` page in place is forbidden because another
owner could skip commit after observing the stale descriptor.

## Progress, cache lines, and ordering

The mechanism adds no locks or atomics. Descriptor state and owner-local page
bits are modified only by the current arena owner; remote threads continue to
touch only isolated remote bitmap metadata. No state transition
waits for another thread. Metadata commitment and payload VM calls may block in
the OS and remain outside the allocator's lock-free progress guarantee.

Each capture/publish/retire is linear in its one bounded span, at most 512 dense
eight-byte records. Capture and publication are cold allocation lifecycle work;
free retirement was already a complete descriptor-span operation. Payload bytes
are never accessed for bookkeeping.

## Verification and measurements

Focused GoogleTests cover canonical encodings, fresh/retained/mixed capture,
complete-span quarantine, inactive-chunk rules, retained slab and medium reuse
with zero backend commit calls, fresh payload failure, exact logical quarantine,
whole-span zero flags, protected-payload free, and descriptor-state failure
before publication. The randomized page-arena model continues to cover spans up
to 32 pages, and production-ceiling tests cover 512 records.

Optimized benchmark and production archive results are recorded in
[the raw benchmark artifact](../../benchmark-results/2026-08-25-payload-state-wsl2-aarch64.txt).
The targeted
benchmark measures retained-state capture for 1, 8, 32, and 512 pages, plus the
complete medium local and remote lifecycles for 9, 32, and 512 pages. These are
explicit-context mechanism results, not public `malloc` measurements.

On the measured WSL2 AArch64 host, retained-state capture takes 3.85/3.43 ns for
one page, 7.01/6.21 ns for 32 pages, and 54.2/38.1 ns for 512 pages with
GCC/Clang. Relative to commit-every-lifetime, the 9- and 32-page complete medium
rows improve by 22% to 37%. The GCC 512-page rows improve slightly after
unrolling external retirement; Clang's remain about 4% slower because its
idempotent VM call was cheaper than complete dense-state validation on this
host. The crossover is a future threshold-policy input. It does not weaken the
mechanism or justify a claim of universal speedup.

The complete production archive grows by 1,852/1,900 text bytes to
74,592/84,283 bytes with GCC/Clang. The cost includes reusable descriptor state,
page-arena composition, slab integration, medium integration, exact quarantine,
and the bounded unrolled dense operations.

## Next boundary

Abandoned-domain medium classification is complete in
[abandoned-medium.md](abandoned-medium.md). Physical discard/decommit and
retained-memory thresholds remain Phase 6 policy built on this mechanism.
