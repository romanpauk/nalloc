# Exact retained-run reclamation

Date: 2026-08-25

Status: Phase 6 owner-exclusive eager ordinary-page transaction implemented;
bounded owner selection is implemented separately and pressure policy remains
open

## Boundary

The first physical-reclamation checkpoint is deliberately an exact mechanism,
not an automatic policy:

```c
nalloc_page_arena_reclaim_retained_range(arena, layout, backend,
                                       first_page, page_count);
```

The caller owns the arena and supplies one quiescent, within-chunk run of
1--512 pages. Thresholds, epochs, age, RSS, pressure, and retained-run selection
are not embedded in the transaction. This keeps later experiments replaceable
and adds no counter, timestamp, queue link, runtime pointer, per-page field, or
owner field.

The operation is cold, noinline, allocation-free, and payload-oblivious. It
performs no lock, atomic operation, polling, tree/hash lookup, or payload read
or write. Its one VM decommit may block in the operating system and is outside
the allocator synchronization progress claim. Normal allocation, same-owner
free, remote free, drain, and logical retirement symbols are unchanged.

## Transaction and failure ownership

The owner performs the inverse of retained allocation publication:

```text
exact-claim free page bits
  -> validate complete external span is RETAINED
  -> decommit one contiguous payload range
  -> replace every descriptor with UNUSED
  -> return page bits to logical selection
```

The exact claim is the exclusion point. No selectable page is decommitted in
place. Fresh or mixed external spans are restored to selection and reported as
unavailable without VM work. A busy span is likewise unavailable.

If decommit fails, the abstraction does not assume the range stayed accessible
or retained. The complete external span becomes `QUARANTINED`, and its page
bits remain claimed. If post-VM descriptor or bitmap publication encounters an
impossible mismatch, the transaction makes the same conservative attempt and
never exposes stale `RETAINED` state as selectable storage. Heap teardown owns
recovery from terminal quarantine.

Successful decommit establishes inaccessible fresh-zero-on-recommit payload,
so `UNUSED` is the exact physical descriptor state. A later allocation observes
fresh state and performs the existing commit path; `calloc` may then reuse the
existing fresh-zero proof. Payload metadata remains entirely out of band and
survives decommit.

## Huge-page interaction

Any decommit attempt clears the owner-local chunk bitmap's successful
huge-advice hint. A successful hole can split prior huge backing, while a failed
operation leaves backing uncertain. Clearing the hint is conservative policy
state, not a claim that a huge page previously existed. If the chunk later
becomes fully committed and dense, the existing publication hook may issue one
new huge-page preference for the complete aligned interior.

The mechanism accepts page granularity, but the initial policy direction is to
prefer complete empty chunks and other large contiguous runs. On the measured
host, decommit+recommit of 512 pages costs only about 60% more CPU time than one
page before any payload refault. Sparse-hole reclamation still requires RSS,
THP split, and fault evidence before becoming an automatic default.

## Cost and ceilings

Time is O(page count), bounded by one 512-page chunk, plus one decommit syscall.
The descriptor transition validates the complete retained span before mutation.
The page bitmap operations touch at most eight owner-local words. There is no
new persistent metadata and all existing layouts remain unchanged.

Against commit `d4730c7`, the production archive grows by 752 bytes with GCC
and 1,048 bytes with Clang, including unwind tables. `page_arena.c` grows by
548/592 bytes and `descriptor_span.c` by 204/456 bytes. The exact transaction
itself is 484/512 bytes. GCC and Clang sizes for owner-local page allocation,
page release, descriptor publication, and descriptor retirement are unchanged.

Seven-repetition optimized WSL2 AArch64 median CPU times for one complete
decommit plus recommit lifecycle are:

| Pages | Payload | GCC 16.2 | Clang 22.1 |
|---:|---:|---:|---:|
| 1 | 4 KiB | 1.37 us | 1.36 us |
| 32 | 128 KiB | 1.41 us | 1.39 us |
| 512 | 2 MiB | 2.21 us | 2.18 us |

Each iteration exact-claims and decommits a retained run, republishes it fresh,
commits it, publishes a committed run, and retires it to retained state for the
next iteration. It does not touch the payload after recommit, so it measures the
allocator/VM transaction but intentionally excludes demand faults and page
zeroing caused by future application access.

## Verification

Focused GoogleTests cover exact success and abort descriptor transitions, a
fresh span and a busy span with zero VM work, injected decommit failure with
exact quarantine, and a protected full 512-page chunk. The ceiling test verifies
one 2-MiB VM range, fresh external state, logical reselection, fresh-state
capture, and huge-advice invalidation without payload access.

The complete 411-test repository suite passes in development, ASan/UBSan, and
TSan builds. Dependency-aware clang-tidy, clang-format, the dependency-free
Release build, both GCC and Clang Release benchmark builds, and MinGW Windows
x64 cross-compilation also pass.

Commands, variability, footprint, and symbol-size evidence are in
[`benchmark-results/2026-08-25-retained-reclamation-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-retained-reclamation-wsl2-aarch64.txt).

## Next boundary

The compact replaceable retention record and bounded owner scan are now in
[retention-policy.md](retention-policy.md), its checked manual owner boundary is
in [runtime-reclamation.md](runtime-reclamation.md), and the first real-runtime
RSS/refault measurements are in
[retention-workloads.md](../experiments/retention-workloads.md).
The [retention-delay experiment](../experiments/retention-delay.md) records the
initial reuse-delay, churn, and delayed-collapse profiles. Next add induced
pressure. The full ordinary-owner retained ceiling is measured separately in
[retention-ceiling.md](../experiments/retention-ceiling.md). Lazy discard needs
an explicit externally represented physical state before it can join allocation
reuse; large retained prefix shrink remains a separate shared-head transaction.
