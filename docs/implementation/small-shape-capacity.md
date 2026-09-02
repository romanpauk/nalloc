# Upper-small slab capacity policy

Date: 2026-09-02

Status: implemented generated policy; focused WSL2 AArch64 diagnostics complete,
quiet-host and Windows runtime measurements remain required

## Change contract

Mechanism and policy owner:

- The existing C40 generator owns immutable `slab_pages` and `slot_count`
  records. This change removes its per-page score penalty.
- Process bootstrap owns density policy and now permits the existing sparse-
  candidate fallback only after slab creation reports no capacity. The slab,
  bitmap, slab-reference, refill, VM, and reclamation mechanisms are
  unchanged.
- Classes below 32 KiB retain the 32-native-page/128-KiB ceiling. The exact
  32-KiB class may search through 128 pages/512 KiB. Every class retains the
  256-slot and one-chunk ceilings. Equal-score candidates select fewer pages.

Mutation and cache-line ownership:

- Generated records are immutable and shared read-only.
- The existing four-byte per-class density record changes one immutable policy
  byte from false to true; it adds no metadata.
- Owner-local and remote-return cache-line ownership is unchanged. No new
  mutable byte or writer is introduced.

Input dimensions and production ceilings:

- The fixed inputs are the 40 C40 class sizes, candidates of 1..32 4-KiB pages
  for the first 39 classes, and 1..128 pages for the exact 32-KiB class, all
  with at most 256 slots.
- Activating one slab in every class now represents 1,008 payload pages, or
  4,128,768 bytes, versus 226 pages and 925,696 bytes under the former
  1,000-ppm page penalty. The owner-domain hard ceiling remains eight 2-MiB
  chunks; this policy does not raise the maximum governed payload range.
- The immutable table remains 40 16-byte records, or 640 bytes. Local and
  remote control records remain one 64-byte cache line each per slab.

Common-path atomics, locks, OS calls, and payload accesses:

- The repeated malloc and free instructions are unchanged. The policy adds no
  branch, atomic, lock, OS call, lookup, or payload access.
- A transition prepares more reusable slots before publishing `slab[class]`.
  It still performs one bounded page-range reservation, one payload commit,
  initialization of external bitmap state, and descriptor publication.
- Local allocation and return remain non-atomic. Remote return remains one
  release bitmap OR and does not touch payload. This policy adds no atomic and
  therefore no new memory-order argument.
- While capacity can grow, dense and empty candidates remain preferred and
  sparse slabs remain draining. Only a failed slab creation at bounded owner
  capacity permits selection of the already-linked sparse head instead of
  returning allocation failure.

Worst-case time and metadata/code-size budget:

- Shape generation scans 32 candidates for 39 fixed classes and 128 candidates
  for one fixed class at configure time. Runtime lookup remains O(1).
- A refill may reserve and commit at most 128 pages, and bounded remote polling
  may inspect at most 128 descriptors.
- Hard-capacity sparse selection uses the existing bounded reuse-queue
  reorder and O(1) head selection. It adds no independently growing dimension
  or scan to the transition.
- Release `libnalloc.so` remains `.text` 97,244 bytes, `.tbss` 480 bytes, and
  `.bss` 1,224 bytes for the former, 200-ppm, and zero-penalty builds. The
  generated table, records, TLS layout, and code structure are identical.

Publication, failure atomicity, and rollback owner:

- `nalloc_small_slab_create` still owns reserve, metadata preparation, bitmap
  initialization, payload commit, descriptor publication, and rollback. The
  shape changes only the already-validated page and slot counts supplied to
  that transaction.
- No reference becomes selectable before complete descriptor publication.
  Failure and quarantine ownership are unchanged.

Focused correctness, scaling, assembly, and footprint evidence:

- The generated-record GoogleTest freezes every new page/slot pair and the
  existing exhaustive reciprocal test checks every offset in every shape.
- Full-capacity tests derive object count from both slabs per chunk and slots
  per slab; they no longer assume the largest class has one slot.
- With sparse fallback disabled, the deterministic 5,000-operation mixed-
  lifetime model reaches the eight-chunk ceiling at operation 4,377 with 399
  live objects under zero-penalty shapes. The production fallback completes
  the same sequence and clean shutdown without raising the ceiling.
- The comparison workload covers the 2-KiB transition cliff, the 32-KiB
  ceiling, a mixed seven-class batch, and page-touching batch-one use. The
  production library has no assembly or footprint delta because only immutable
  record values change.

## Selected policy and prepared epoch

The old score was:

```text
(tail bytes + 128 control bytes + 8 descriptor bytes/page) / useful bytes
  + pages * 1,000 ppm
```

The page penalty deliberately kept all production shapes between one and
eight pages. It also made the 2-KiB class hold only 12 slots and every class at
16 KiB or larger hold one slot. A batch then repeatedly entered the complete
refill transition even though the arithmetic hit itself was fast.

The new score retains byte overhead but sets the independent page penalty to
zero. The fixed 128-byte control cost is consequently amortized over more
objects. Classes through 512 bytes reach the 256-slot ceiling. Upper classes
use 28, 30, or 32 pages where that minimizes byte overhead. In particular:

| Class | Former pages / slots | New pages / slots |
|---:|---:|---:|
| 2 KiB | 6 / 12 | 32 / 64 |
| 8 KiB | 6 / 3 | 32 / 16 |
| 16 KiB | 4 / 1 | 32 / 8 |
| 32 KiB | 8 / 1 | 128 / 16 |

The 128-page last row is a later targeted exception, not a global relaxation.
With the shared page provider, a 512-object 32-KiB batch otherwise crosses the
complete slab transition 128 times. Sixteen slots cut that to 32 transitions
without adding a fast-path instruction or crossing a 2-MiB chunk. In the
touched alternating medium/small workload, the final nine-repetition run gives
nalloc a 147.572-ns median versus jemalloc's 217.678 and TCMalloc's 332.010.
Direct untouched 32-KiB
allocation remains faster than TCMalloc; the remaining first-use cost was
metadata page residency and is handled by the separate bounded preparation
policy in [shared-page-containers.md](shared-page-containers.md).

This is the same prepare/consume/transition model used elsewhere: refill
validates and publishes a bounded batch of slots, allocation consumes it until
the explicit exhausted reference transfers control, and no capacity check is
added beyond the existing consume signal. At hard capacity, transition consumes
already-published sparse capacity before reporting failure; it does not repair
or revalidate the repeated path.

## Focused diagnostic result

Three-repetition, CPU-0-pinned Release diagnostics compared the former
1,000-ppm policy, a 200-ppm candidate, zero penalty, the system allocator,
jemalloc, and mimalloc. The host was on battery and WSL2 showed high
run-to-run variability, so these numbers select a policy direction rather than
establish an allocator-wide ranking.

| FIFO case | Former | 200 ppm | Zero | Best competitor median |
|---|---:|---:|---:|---:|
| 2 KiB, batch 64 | 28.17 ns/pair | 29.05 | 20.21 | jemalloc 22.34 |
| 32 KiB, batch 32 | 67.37 ns/pair | 32.54 | 29.51 | mimalloc 39.74 |
| mixed upper-small, batch 64 | 43.55 ns/pair | 14.86 | 12.32 | jemalloc 12.72 |

The mixed case cycles through 128, 256, 1,024, 2,048, 8,192, 16,384, and
32,768 bytes. The zero-penalty candidate is the only policy that improved both
endpoint cases and matched the best measured allocator in the mixed case.

Batch-one touch diagnostics observed two timed minor faults for every nalloc
shape. Median nalloc pre-timed/post-timed RSS was approximately 1.7/1.8 MiB in
every case, with differences within one 4-KiB page between shape variants.
This confirms that Linux `mprotect` commitment does not fault unused pages.
It does not establish an OS-independent committed-memory result.

Raw child commands, allocator hashes, samples, RSS, faults, and variability are
in the files below. The policy sweep, deterministic capacity boundary, final
footprint, and verification commands are summarized in
[`2026-08-29-upper-small-capacity-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-upper-small-capacity-wsl2-aarch64.txt).

- [`2026-08-29-size-class-shape-throughput-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-size-class-shape-throughput-diagnostic-wsl2-aarch64.txt)
- [`2026-08-29-size-class-shape-mixed-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-size-class-shape-mixed-diagnostic-wsl2-aarch64.txt)
- [`2026-08-29-size-class-shape-touch-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-size-class-shape-touch-diagnostic-wsl2-aarch64.txt)
- [`2026-08-29-size-class-shape-boundary-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-size-class-shape-boundary-diagnostic-wsl2-aarch64.txt)
- [`2026-08-29-upper-small-current-diagnostic-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-upper-small-current-diagnostic-wsl2-aarch64.txt)

## Accepted tradeoff and remaining gate

Linux and similar demand-paged backends pay virtual accessibility for the full
prepared slab but resident payload pages only when the application touches
them. Fewer, denser slabs also reduce external control records and descriptor
transition frequency for the same live batch.

Windows `MEM_COMMIT` charges the complete prepared range even before payload is
resident. The worst one-slab-per-class charge grows by 2,809,856 bytes
per thread, plus 393,216 bytes for the 32-KiB follow-up, or 3,203,072 bytes in
total. This is accepted provisionally because allocation speed is the first
priority and the 512-KiB per-slab and one-chunk ceilings already
bound the policy. A native Windows working-set/commit-charge comparison is a
required portability gate. If it is unacceptable, the competing policy is a
platform profile or progressive prepared commitment decided at transition;
the normal consume path must not gain a repeated structural check.

Quiet native-host repetitions, the complete C40 batch matrix, remote-return
scaling, and perf/TLB counters remain necessary before making a broad
performance claim.
