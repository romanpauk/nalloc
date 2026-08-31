# Generated allocation regime and alignment policy

Date: 2026-08-25

Status: 32-KiB small and provisional 1-MiB medium request ceilings selected for
the 4-KiB profile; medium exhaustion independently prepares a 2-MiB shared
variable container

## Boundary

This package is a read-only policy layer over the existing C40 slab, one-chunk
medium, and variable-slot large mechanisms. It does not allocate, publish
metadata, call the OS, or introduce a public allocation API. Given a bounded
nonzero size and power-of-two alignment, it returns one compact eight-byte
route:

```text
uint32_t page_count
uint8_t  size_class
uint8_t  regime
uint16_t reserved
```

Small routes carry a class ID. Medium and large routes both carry the exact
page-rounded run length; backing-zone selection remains a cold large-container
policy decision. Invalid inputs have a distinct route.

The generated immutable policy record contains only a 16-bit medium-page
ceiling. Two records occupy four bytes:

```text
candidate 0:  64 pages = 256 KiB
candidate 1: 256 pages =   1 MiB  (generated default)
```

The 32-KiB small ceiling, 4-KiB page geometry, and 16-byte fundamental
alignment are derived from the generated size-class profile and validated with
compile-time assertions instead of being repeated per record.

## Routing

The validating boundary requires the current production 4-KiB page profile,
nonzero size and alignment through the one-GiB production ceiling, a
power-of-two alignment, and a canonical policy. Public zero-size and
`aligned_alloc` conformance remain above this internal mechanism.

The direct mapper, after those preconditions, performs:

1. For requests through 32 KiB and alignment through 4 KiB, round size up to
   `max(alignment, 16)` and map that value through C40.
2. Otherwise, route requests through the selected 64- or 256-page ceiling with
   alignment at most 4 KiB to medium and return the rounded page count.
3. Route larger sizes or alignment above 4 KiB to variable-slot large and
   return the exact rounded page count.

Two narrower constructors consume work already completed by a trusted caller.
One accepts a canonical C40 class; the other accepts a non-small native-page
count and a canonical medium-page ceiling. They only pack the eight-byte route
and never repeat size alignment, C40 mapping, page rounding, or policy-record
validation. The Linux preload transition uses the generated default ceiling as
a compile-time scalar, while the generic runtime retains the replaceable policy
record. Exhaustive tests compare the narrow constructors with the general
mapper for all 40 classes, both policy records, and every non-small page count
through the one-GiB production ceiling.

Every slab starts on a native-page boundary. Exhaustive testing over every
small size and power-of-two alignment from 1 through 4,096 proves that the
selected class size is at least the request and divisible by the effective
alignment. Thus every slot address satisfies the requested alignment without a
payload prefix, per-object offset, alternate slab shape, or lookup table.
Alignment above one page cannot rely on an arbitrary slab/page-range anchor and
therefore does not enter small or the current native-page-aligned medium
mechanism.

The bounded small-size check proves the direct alignment addition cannot
overflow. The generated medium and one-GiB large ceilings prove page rounding
cannot overflow and page count fits 32 bits. The validating path rejects a
non-4-KiB profile or an over-ceiling size/alignment rather than silently
narrowing or applying an incompatible generated policy.

## Ownership and cost

All policy bytes are immutable/read-only. There is no mutable cache line,
atomic, lock, OS call, allocation, or payload access. The inline path uses
arithmetic and the existing `clz` C40 mapper. Slow validation is out of line.

The production object is 460 bytes with GCC and 436 bytes with Clang, including
the four-byte candidate table and three validating/cold functions. The complete
core archive grows by exactly that object: 75,924 to 76,384 bytes with GCC and
86,331 to 86,767 bytes with Clang. No per-thread, per-page, or per-allocation
state grows. Selecting the default adds no table byte, instruction, mutable
state, or archive text; it is a generated constant and inline record address.

At the later preload instruction-trim checkpoint, direct construction removes
120 bytes from both GCC and Clang preload transitions. The isolated route
benchmarks are about 1.3 ns on the measurement host, but their loop/barrier
overhead dominates such small value construction; allocator-level retired
instructions and assembly are the acceptance evidence. See
[`2026-08-29-canonical-route-instruction-trim-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-canonical-route-instruction-trim-wsl2-aarch64.txt).

## Decision evidence

The 32-KiB small ceiling is selected for the current C40/4-KiB profile. In
optimized steady-state measurements, exact 8-, 16-, and 32-KiB slab
allocate/local-return operations take 8.19--8.26 ns with GCC and 9.73--9.83 ns
with Clang. Equivalent 2-, 4-, and 8-page medium lifecycles take 174--179 ns and
185--193 ns. At 32 KiB, small remote-return/drain/reuse takes 108/113 ns versus
305/315 ns for the medium path. This measures the implemented mechanisms and
does not claim public `malloc` latency.

For a uniform 1..32,768 request sweep, C40 class bytes/request remain 8.33% at
16-byte alignment and rise to 12.50% at 4-KiB alignment. The incremental C40
rounding over alignment-rounded bytes falls from 8.28% to zero over that range;
alignment inflation is explicit, not hidden in metadata.

The inlined mapper costs 1.01/1.05 ns for randomized small requests and
1.78/1.56 ns for randomized small alignments with GCC/Clang. Constant 64-byte
and constant over-aligned routes fold to about 0.22 ns benchmark-loop overhead.
Mixed-regime routing is below 1.1 ns. GCC removes unreachable medium/large work
from the bounded random-small loop; both compilers fold fixed routes.

The first retained single-size comparison was deliberately inconclusive. At
256 KiB, large was 3--7% faster than medium; at 1 MiB, GCC was effectively tied
and Clang medium was 20% faster. It did not measure reuse between size phases,
selected virtual slots, or retained physical pages.

The completed threshold benchmark composes the actual medium and large
runtimes through each candidate. Its phase workload cycles page-rounded
64/96/128/192/256-page requests, warming and touching each payload page before
timing retained allocator-only lifecycles. Its sparse-survivor workload keeps a
64-page allocation live while 96/128/192/256-page requests churn. The payload
touch is user-side, untimed setup; allocation/free itself continues to avoid
payload access. Platform residency is read over the exact merged committed
ranges after logical free.

Seven-repetition WSL2 AArch64 Release medians are:

| Workload / medium ceiling | GCC | Clang | Resident pages | Selected slots |
|---|---:|---:|---:|---:|
| phase reuse / 256 KiB | 359 ns | 424 ns | 736 | 5 / 2,560 pages |
| phase reuse / 1 MiB | 337 ns | 375 ns | 256 | 1 / 512 pages |
| sparse survivor / 256 KiB | 388 ns | 468 ns | 736 | 5 / 2,560 pages |
| sparse survivor / 1 MiB | 366 ns | 406 ns | 320 | 1 / 512 pages |

Thus the 1-MiB request ceiling was 6--13% faster in those mixed workloads and reduced
retained resident pages by 56--65%. That experiment compared medium reuse with
the now-retired size-segregated fixed-slot large path. It still explains the
current generated default, but no longer validates the cutover against the
variable-slot large container. Both records remain so a renewed identical-input
experiment can select policy without changing mechanism.

The shared large-group claim line remains a separate scaling constraint.
Distributed versus identical extent cursors both rise from roughly 12--14 ns
at one thread to 0.9--1.1 us at eight threads on this host. Cursor dispersion
helps some eight-thread runs but cannot remove ownership-line contention;
public policy must distribute threads across independent groups rather than
concentrate them on one group.

Raw environment, commands, variability, alignment sweeps, assembly, and
footprint are in
[`benchmark-results/2026-08-25-allocation-policy-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-allocation-policy-wsl2-aarch64.txt)
and the final cutover evidence is in
[`benchmark-results/2026-08-25-threshold-selection-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-threshold-selection-wsl2-aarch64.txt).

## Next boundary

The immutable dispatcher in
[`allocation-runtime.md`](allocation-runtime.md) composes all three regimes and
keeps this generated request decision out of runtime mechanisms. The current
2-MiB medium backing target is separately selected by sparse and sustained
preload measurements in [`large-runtime.md`](large-runtime.md). The next
cutover gate must compare the 256-KiB and 1-MiB request boundaries with that
same shared variable mechanism; until then the 1-MiB cutover remains
provisional rather than a current apples-to-apples result.
