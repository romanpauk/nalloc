# Abandoned medium-run reconciliation

Date: 2026-08-25

Status: archived exact-page-run Phase 5 checkpoint. Production medium no longer
belongs to the ordinary owner arena; its container discovery and reconciliation
use the shared variable-slot pool described in
[medium-slots.md](medium-slots.md), 2026-08-29.

## Boundary

The stable owner domain is shared by slab and medium regimes, so its reaper
must prove both regimes empty before retiring a chunk or registry slot. The
reusable `nalloc_medium_reconcile_abandoned` operation composes one current
returned-run drain with a bounded read-only classification of the medium
descriptors that remain in the recovered arena. The existing cold
`nalloc_small_reaper` invokes slab reconciliation first and medium
reconciliation second; its name remains an internal historical detail until
the public runtime composition is introduced.

No allocator state moves into payload. The operation uses the dense descriptor
shadow, guarded run-head plane, owner-local arena bitmap, and isolated registry
queue already owned by the medium lifecycle. It adds no persistent metadata,
runtime pointer, cache-line padding, or geometry region. At this checkpoint the
416-byte owner thread state and 88-byte caller-owned reaper remained unchanged;
biased-reference/prepared-medium state later reached 432 bytes, and the current
variable-large composition is 456 bytes.

## Transaction and races

After stable-domain adoption has already drained the returned-run snapshot
visible during `ADOPTING`, the reaper:

1. drains one newer registry snapshot that may have arrived after adoption;
2. scans only the arena's at most eight described chunks;
3. skips canonical free and slab records;
4. requires the first page encountered for a run to be its exact descriptor
   anchor and validates the complete descriptor span against allocated arena
   bits;
5. resolves the arithmetic external head and checks owner token, page count,
   usable size, native alignment, payload flags, and lifecycle generation;
6. classifies exact `LIVE`, `RETURNING`, or `RETURNED` states as live for this
   pass;
7. republishes the reduced arena `ABANDONED` if either a slab or run remains,
   otherwise retires empty chunks and closes the registry slot.

A remote free can advance one head monotonically through
`LIVE -> RETURNING -> RETURNED` while classification runs. The field reader
makes at most three fresh acquire snapshots. A mismatch followed by another
attempt is publisher progress; a stable `RETURNING` state is accepted
immediately, so a paused publisher is never polled for completion. A descriptor
observed before a concurrent return conservatively causes one extra abandoned
cycle. If the descriptor is absent, no legitimate medium publisher can still
be before queue publication: such a publisher would retain that live span.

The initial drain may detach only fully `RETURNED` heads. It validates the
complete bounded chain before mutation, retires descriptors to `RETAINED`, and
returns owner-local page bits. A later publication stays queued under the same
stable token and is handled by the next adoption. No return is attributed to a
new owner generation.

Malformed descriptor, arena, or run-head state reports terminal cleanup
failure. The composing reaper release-transitions the exact active registry
domain to `QUARANTINED`, preserving outstanding publisher counts and rejecting
new leases. It neither closes nor reallocates uncertain pages.

## Cost and progress

The independently growing dimensions are capped at eight owner chunks and 512
descriptors per chunk. A valid run advances the classification scan by its page
count, so each descriptor record is visited at most once in that pass.
Run-head stabilization is a fixed
three-attempt bound, not an unbounded nested scan. This is cold thread-lifecycle
work; local allocation, same-owner free, and remote free source and assembly
paths are unchanged.

The reaper exclusively writes the recovered ordinary arena and slab-local
bitmaps. Remote slab writers touch only remote bitmap lines; remote medium
writers touch only their run head and the registry line. Reconciliation adds no
lock, spin, OS call, or payload read/write. Registry and run-head CAS failures
are shared progress. VM calls remain absent from this transaction.

## Verification and measurements

Focused GoogleTests cover live classification followed by returned-run drain,
the complete eight-chunk ceiling, protected payload across
abandonment/reaping/remote return, exact registry quarantine for a corrupt run
head, and four concurrent remote publishers racing the reaper over 64 runs.
Existing slab abandonment, returned-chain, manifest, registry, and
owner-recovery suites remain the lower-level model evidence. The complete
326-test development, ASan+UBSan, and TSan suites pass, as do
clang-format, dependency-aware clang-tidy, dependency-free Release, and MinGW
Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times for the complete
live-abandon, first reaper pass, remote return, final reaper close, owner
reregistration, chunk reacquisition, and medium reallocation lifecycle are:

| Run size | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| 9 pages | 18.76 us | 19.62 us |
| 32 pages | 18.67 us | 19.49 us |
| 512 pages | 18.63 us | 20.47 us |

This benchmark deliberately includes repeated manifest publication/restoration
and complete descriptor validation across both reaper passes, registry
close/reregistration, and chunk return/reacquisition. It is not allocation/free
latency. Run size has little GCC effect because the scan skips a validated run
by its span count; the Clang 512-page result is about 1.0 us higher on this host
and remains input to later threshold/code-shape work.

The production archive grows by 1,332/2,048 text bytes to 75,924/86,331 bytes
with GCC/Clang. `medium_runtime.c` grows by 972/1,488 bytes and
`small_runtime.c` by 360/560 bytes. No persistent state grows. Raw commands,
variability, assembly notes, and final verification are in
[`benchmark-results/2026-08-25-abandoned-medium-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-abandoned-medium-wsl2-aarch64.txt).

## Next boundary

Generated regime/alignment routing and its threshold evidence are recorded in
[allocation-policy.md](allocation-policy.md). Implement fixed-geometry large
extent classes next, then compare the two generated medium/large cutovers.
