# Phase 7 Linux allocator entry points

Status: constrained `libnalloc.so` with zero-default cached/contiguous small
slots, one shared variable-page-slot model for medium/large policy routes, and
a non-waiting explicit purge step, 2026-09-02

The production C entry layer is `src/allocator.c`. The word `preload` is
reserved for the LD_PRELOAD smoke test, workload, comparison tooling, and
historical measurement filenames; it is not an allocator mechanism or symbol
prefix.

## Change contract

Mechanism and policy owner:

- `nalloc_process_runtime` is the reusable, allocation-free composition
  mechanism for one geometry, ordinary node pool, extent pool, and immutable
  allocation contexts.
- The Linux allocator entry layer owns singleton publication, TLS registration, C ABI
  semantics, and failure-to-`errno` translation.
- The first process policy uses G1 geometry with existing smaller-profile
  fallback, all ordinary claim groups, all 4,095 owner slots, the measured
  default allocation policy, a two-attempt chunk-claim budget, and the existing
  75% dense threshold. These values are explicit bootstrap policy, not VM or
  slab mechanism.

Mutation and cache-line ownership:

- Bootstrap has one CAS-elected writer. A release store publishes a completely
  initialized process root; acquire loads consume it. Failed bootstrap is
  terminal for this initial process lifetime.
- The process state and the relaxed thread-slot hint occupy separate cache
  lines. The slot hint pays one RMW per registering thread, never per
  allocation.
- Explicit purge callers share one separate claim/cursor line. A caller attempts
  the claim once and returns `BUSY` rather than spinning or waiting.
- Each registered thread exclusively mutates 1,432 bytes of initial-exec TLS:
  the pointer-free 448-byte `nalloc_thread` state, 40 lazily bound 24-byte
  class cursors, and one 24-byte recent-slab return lane. Existing isolated
  remote-return records remain the only shared free targets.
- The process composition root lives in the DSO's private data mapping. Node,
  geometry, and allocation metadata remain in their existing separately mapped
  guarded regions. Nothing is added to payload pages.

Input dimensions and production ceilings:

- The first DSO is Linux-only and startup-preload-only.
- One process runtime is 960 bytes on the supported 64-bit ABI. Each thread
  adds 1,432 bytes of TLS state.
- Manual purge adds one 64-byte BSS claim/cursor line and uses a 65,600-byte
  outlined stack frame only after winning the claim.
- The 4-KiB G1 bootstrap commits exactly 404 KiB of external allocator
  metadata: the 12-KiB geometry root, 120-KiB node pool, 256-KiB registry
  plane, one 4-KiB registry commit-state page, and 12-KiB extent pool. It commits
  no payload page.
- At most 4,095 simultaneously registered owner domains are available. The
  current checkpoint does not recycle slots automatically when threads exit,
  so its process-lifetime registration ceiling is also 4,095.
- Allocation requests use the existing one-GiB maximum and fixed geometry
  profile fallback.

Common-path atomics, locks, OS calls, and payload accesses:

- Local small `malloc` first consumes a zero-safe class cursor: size mapping,
  one TLS cursor selection, one cached-count decrement, one byte slot-ID load,
  and address arithmetic. It has no lifecycle-state branch, singleton atomic,
  lock, or OS call on a cached hit. Zero-filled unregistered TLS has a null
  external-bitmap pointer, naturally fails this attempt, and reaches
  registration out of line. Each class is bound only after it is first used.
- Every non-small request consumes an exact page-rounded range from one 24-byte
  owner-local `(next page, remaining pages, container, reuse head/tail, live)`
  record. Ordinary alignment needs only the capacity comparison; over-alignment
  adds bounded address rounding. A hit has no extent class lookup, atomic, OS call,
  descriptor validation, medium/large policy branch, or payload access.
  Exhaustion drains/selects at most four inactive containers before a fallible
  backing-container/VM transition. Medium and large policy differ only in the
  next-container target passed to that transition.
- Same-owner variable-slot free rewinds an exact current frontier directly.
  Older returns update only the start segment's owner bitmap; cross-owner free
  performs one release OR in the separate remote line and does not access
  payload.
- Same-owner `free` first consumes a bound recent-slab lane. A miss loads the
  published dense page descriptor once, then selects the descriptor's small
  class cursor or attempts the exact variable frontier. Only a range/ownership
  miss enters the out-of-line route. None of these paths accesses payload;
  cross-owner slab free retains its one release bitmap RMW.
- Bootstrap and first use of a thread are cold and may reserve/commit VM or use
  one relaxed slot-hint RMW. `calloc` and moving `realloc` access payload only
  for their specified user-visible semantics.
- `nalloc_purge` is an explicit cold operation. It advances one process
  reclamation generation, services the caller's registered owner once, and
  returns without waiting for other owners.

Worst-case time and metadata/code-size budget:

- Process bootstrap initializes a number of node claim groups linear in the
  selected fixed geometry and prepares the bounded 4,095-slot registry plane.
  It is process-cold work. Thread registration scans at most 4,095 slot bits.
- A thread arriving while another thread is still initializing does not poll or
  wait: its allocation fails with `ENOMEM`. This preserves allocator progress
  rules but is a deliberate compatibility limitation to remove in a later
  bootstrap-fallback checkpoint.
- The DSO adds one shared C wrapper implementation, not per-class or per-type
  copies. Release `.text`, exported-symbol count, and TLS size are acceptance
  evidence for this slice.

Publication, failure atomicity, and rollback owner:

- `nalloc_process_runtime_bootstrap` initializes caller-owned unpublished
  storage in place. On a nested bootstrap failure it releases extent-pool,
  node-pool, and geometry reservations in reverse ownership order. A failed OS
  release preserves the exact cleanup handle and reports cleanup-required.
- The allocator singleton publishes `READY` only after the complete root is
  canonical. It never releases the root during process teardown because later
  ELF destructors may still allocate; the OS owns final process reclamation.
- Recursive allocation while the elected thread is bootstrapping observes
  `INITIALIZING` and fails promptly. Bootstrap itself is required to remain
  allocation-free.

Focused correctness, scaling, assembly, and footprint evidence:

- A GoogleTest bootstraps the reusable root, registers a thread, allocates and
  frees through it, and closes/releases the complete lifecycle.
- The same adapter is compiled without ELF aliases into GoogleTest; sixteen
  concurrent first users exercise one-writer publication, prompt contender
  failure, post-publication TLS registration, and allocation/free under
  sanitizer and TSan builds without interposing the test runner.
- A C child not linked with nalloc exercises the malloc family under an actual
  `LD_PRELOAD=$<TARGET_FILE:nalloc>` CTest invocation and checks that returned
  addresses belong to nalloc through a small diagnostic symbol.
- Optimized unsanitized inspection records `libnalloc.so` sections, dynamic
  exports, TLS bytes, and malloc/free assembly. Broader throughput measurements
  begin only after this executable boundary is proven.

## Initial compatibility boundary

This checkpoint is a measurement preview, not yet a drop-in allocator for
arbitrary applications. It deliberately excludes `dlopen()` after process
startup, automatic thread-exit abandonment/reaping, `fork()` coordination,
bootstrap contention fallback, and forwarding foreign pointers to another
allocator. A foreign pointer passed to `free` is ignored; foreign-pointer
`realloc` fails with `ENOMEM`. This avoids unsafe loader recursion and will be
replaced only after the real-allocator handoff and loader lifecycle have focused
tests.

The first supported environment is a dedicated child process that loads
`libnalloc.so` at startup, performs allocation after bootstrap can complete,
keeps registered threads alive for the measured interval, and exits without
unloading the DSO. This is sufficient to build the separate-process benchmark
matrix without interposing GoogleTest or the benchmark driver itself.

## Initial Release evidence

The optimized WSL2 AArch64 build has 85,852 bytes of `.text`, 1,224 bytes of
process `.bss`, and exactly 416 bytes of `.tbss` per thread. The process root is
1,024 bytes of that `.bss`; the two shared atomic words are separately aligned
cache lines. Hidden core visibility leaves thirteen intended dynamic function
names, and exact ELF aliases make every normal/prefixed pair share one address
and instruction body.

The shared object currently reuses one PIC build of `nalloc_core` instead of
compiling a second private copy. That keeps the build graph and source ownership
small, but direct static primitive benchmarks are now also PIC and should not be
compared blindly with earlier non-PIC assembly/footprint baselines. Phase 7's
static/shared/LTO evaluation will keep or split those variants based on measured
runtime and build/code-size cost. The 85.9-KiB DSO `.text` is a baseline to
reduce, not an accepted final footprint.

The complete cold process-root bootstrap plus release has a seven-repetition
Google Benchmark median of 183.569 microseconds. It includes fixed-geometry
reservation, all 1,792 ordinary claim groups, all 4,095 owner slots, the large
pool, validation, and reverse release; it is warmed out of API throughput runs.

The first independent workload allocates 1,024 live 64-byte objects and then
frees them, repeated for 20,480,000 warmed pairs. Seven optimized child
processes produced medians of 16.495 ns/pair for the system allocator,
14.103 ns/pair for the installed jemalloc 5.3.0, and 25.775 ns/pair for nalloc.
Nalloc is therefore 56.3% slower than the system allocator and 82.8% slower
than jemalloc in this one initial workload. This is useful negative evidence:
ELF/TLS/bootstrap overhead is now measurable and the local entry/free path has
a concrete optimization target. It is not an allocator-wide result; it covers
one size, one thread, no payload touch, and TCMalloc is not installed on this
host. Raw commands, environment, every sample, footprint, and limitations are in
[`benchmark-results/2026-08-25-preload-smoke-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-smoke-wsl2-aarch64.txt).

## First fast-path iteration

The first follow-up makes live batch size independently selectable and warms at
least 1,048,576 allocation/free pairs regardless of batch. The production
change then removes two redundant operations from the registered path:

- `malloc` inlines the existing trusted allocation dispatcher once, leaving
  refill and every other regime out of line;
- `free` derives the page once at the public fixed-window boundary and passes
  it through regime routing, while slab free consumes the already loaded dense
  descriptor instead of deriving and loading it again.

No metadata layout, TLS size, atomic protocol, payload access, or production
ceiling changes. On the same WSL2 AArch64 host, seven CPU-pinned `perf stat`
runs over identical warmed 64-byte workloads measured these changes against an
isolated build of the preceding commit:

| Live batch | Cycles | Instructions | Branches |
|---:|---:|---:|---:|
| 1 | -13.1% | -13.9% | -18.7% |
| 1,024 | -6.8% | -4.9% | -4.5% |

DSO `.text` grows from 85,852 to 86,268 bytes (+416, 0.48%); `.tbss` remains
416 bytes and `.bss` remains 1,224 bytes. In the subsequent same-run allocator
comparison, nalloc used 9.0% more cycles than jemalloc at batch 1 and 60.0% more
at batch 1,024. The latter is traced to repeated exact page scans after the one
per-class partial hint overflows. Direct small-slabs and allocation-runtime
pairs remain about 8 and 13 ns respectively, so the mechanism is not being
replaced blindly. A proposed tiny/wide mapper split retired fewer instructions
but did not reduce cycles and added code, so it was rejected.

Commands, counter totals, environment, installed allocator versions, and the
rejected experiment are recorded in
[`benchmark-results/2026-08-25-preload-fast-path-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-fast-path-wsl2-aarch64.txt).

## Predecessor owner-local partial-slab index

The first measured index iteration replaced repeated exact repair scans with
an index built by the first exact scan. Each candidate uses eight bytes of
previously reserved padding in its external 64-byte owner-local slab record: a
compact encoded next page ID, expected availability, and expected density
category.
The table's existing partial hint becomes the head. Dense candidates are
ordered by increasing availability, followed by empty and then sparse slabs.
Subsequent refill pops one head in O(1). Occupancy drift forces an exact rebuild,
and retirement discards the advisory chain before releasing a descriptor.

The index adds no mapped metadata or TLS bytes and does not change active
allocation, ordinary same-owner free, or remote free. Rebuild uses a bounded
2,056-byte cold stack table for 257 availability buckets and may inspect at most
the owner's 4,096 pages. DSO `.text` grows by 1,088 bytes over the first fast-
path candidate.

Seven pinned release runs leave the 64-byte batch-1 counters unchanged. At
batch 1,024, cycles fall from 466,024,369 to 280,107,240 (-39.9%), instructions
fall 42.5%, and branches fall 48.5%. In the same run, nalloc uses 3.3% fewer
cycles than jemalloc, 9.9% fewer than the system allocator, and 10.1% fewer
than mimalloc. Nalloc still executes 46.6% more instructions than jemalloc in
that case, so this validates the refill diagnosis without establishing a
general lead. A heads-only index variant saved 96 text bytes and 1,028 cold
stack bytes but cost about 2% more cycles, so it was rejected.

Raw counters, focused Google Benchmark results, footprint, environment, and
limitations are recorded in
[`benchmark-results/2026-08-25-preload-partial-index-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-partial-index-wsl2-aarch64.txt).

## Complete owner reuse queue

This iteration removes the reconstruction boundary itself. Every queued-slab
full-to-partial transition prepends a compact page ID to one complete owner-only
queue. Later occupancy changes set a reorder bit; refill derives occupancy from
only those slabs and density-orders them. Cold
retirement finds the target before mutation and unlinks it directly after the
validating retirement succeeds. Corrupt topology is rejected instead of causing
an arena-wide reconstruction.

Each slab now uses only four padding bytes for its encoded next ID. The change
adds no TLS, BSS, mapped metadata, atomic operation, or payload access. The
Release DSO is 89,052 bytes of `.text`, 416 bytes of `.tbss`, and 1,224 bytes
of `.bss`: `.text` is 1,696 bytes (+1.9%) above the predecessor index. This
cost removes the repeated validating descriptor scan that dominated several
larger-class preload workloads.

Pinned measurements over five million allocation/free pairs reduced the
4-KiB/batch-16 wall time from 311 ns/pair to about 8--9 ns/pair, and the
16/32-KiB cases from 567/623 ns to about 20 ns. The 64-byte/batch-1,024 case
used 165.1 million cycles versus 291.0 million for jemalloc, while the
4-KiB/batch-16 case used 216.4 million versus 115.2 million for jemalloc.
At that checkpoint nalloc remained slower for batch 1 and the upper one-slot
classes. The result
removes an algorithmic cliff; it does not establish a general lead.

Raw commands, counters, predecessor timings, isolated reorder measurements,
footprint, and limitations are recorded in
[`benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-candidate-chain-wsl2-aarch64.txt).

## Active return epoch

The next iteration prepares data for repeated consumption instead of decoding
the same structure after each allocation. `malloc` classifies a request once
and passes that route through allocation. A successful small allocation keeps
one 24-byte TLS return lane for its slab: payload base, direct external local-
bitmap address, reciprocal, slab-page count, and a shift for power-of-two
classes. Same-slab `free` then performs one range test, shift or multiply-high,
and ordinary bitmap return. It does not load the dense descriptor or recheck
class, anchor, owner, shape, or policy.

One lane alone favors immediate/recent return but cannot represent a FIFO batch
spanning several slabs. Growing a linear recent-slab array would increase TLS
and add a search to every free. Instead, a miss consumes the immutable eight-
byte page descriptor already active by slab publication. That O(1) fallback
is isolated in a 328-byte out-of-line function, keeping the 376-byte public
`free` body and its lane-hit instruction footprint compact. Non-slab regime
work remains in the generic out-of-line dispatcher.

On the same pinned WSL2 AArch64 workload and complete-candidate-chain baseline,
seven-run arithmetic means are:

| Request / live batch | Baseline cycles | Active cycles | Change |
|---|---:|---:|---:|
| 64 / 1 | 279,029,887 | 192,701,900 | -30.9% |
| 64 / 1,024 | 165,096,740 | 163,513,440 | -1.0% |
| 4,096 / 16 | 216,439,992 | 213,681,504 | -1.3% |
| 16,384 / 16 | 486,904,565 | 487,665,407 | +0.2% |
| 32,768 / 16 | 487,858,239 | 484,497,021 | -0.7% |

At 64 bytes/batch 1, nalloc now uses 23.9% fewer cycles than the same-session
jemalloc result, but 32.7--32.8% more than mimalloc and the system allocator.
At batch 1,024 it uses 43.9% fewer cycles than jemalloc and about 49% fewer than
mimalloc/system. These remain narrow single-thread results, not a general
ranking.

The focused allocate/return Google Benchmark shows why both representations
remain useful. Active power-of-two class medians improve from 5.94--6.19 ns
to 5.51--5.72 ns. Representative reciprocal classes are neutral to modestly
faster at 5.88--5.98 ns because their generic multiply-high was already cheap;
their larger benefit in the public path is removal of descriptor and owner
rediscovery.

The GCC Release DSO has 90,268 bytes of `.text`, 440 bytes of `.tbss`, and
1,224 bytes of `.bss`. Relative to the complete candidate chain this is +1,216
text bytes (+1.4%), +24 TLS bytes, and no BSS or mapped-metadata growth.
Splitting the registered `nalloc_thread` consumer from its noinline registration
transition also prevents Clang from calling thread bootstrap on every malloc;
Clang batch-1 falls from 297.5 million to 187.0 million cycles. AArch64
inspection shows the lane hit as unsigned range arithmetic, a direct shift or
`mul`/high-half shift, and ordinary owner-local bitmap stores. It has no atomic,
call, descriptor load, or payload access. Full commands, counters, rejected
layouts, footprint, and limitations are recorded in
[`benchmark-results/2026-08-25-preload-prepared-return-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-return-wsl2-aarch64.txt).

## Zero-default small allocation epoch

This checkpoint removes thread-lifecycle checks and bitmap mutation from
the repeated small-allocation dependency chain. The C40 class table is followed
by one permanent non-small sentinel. Each TLS active entry is a biased reference:
zero means exhausted and `page_id + 1` means live. Therefore freshly zeroed,
unregistered TLS safely executes the ordinary attempted consume and fails before
geometry access. Registration, regime routing, and refill remain in the exact
out-of-line transition.

The existing 64-byte owner-local record divides its 28 tail bytes into a
21-byte slot-ID stack, one byte cached count, a two-byte contiguous sequence,
and the existing four-byte reuse link. A cached hit decrements the count and
loads one byte. When the cache is empty, a contiguous hit advances the first
slot and decrements its count. Empty consumable capacity enters one out-of-line
transition. A backing sequence of at least four slots is published directly;
a shorter first sequence enters a bounded fallback that extracts at most 21
fragmented IDs. Local free pushes while the stack has room; on full capacity it
sets only the returned slot in the backing bitmap. It does not flush or revisit
already consumable state. Consumers therefore use published data until its
exact exhaustion signal.

The active table grows from 328 to 336 bytes because it holds 41 biased
references instead of 40 raw IDs. `nalloc_thread` consequently grows from 416
to 424 bytes, and the allocator TLS composition from 440 to 448 bytes. No mapped
metadata, payload metadata, atomic operation, or payload access is added. The
extra sentinel avoids a separate medium/large branch before the failed attempt.

Pinned GCC 16.2 Release `perf stat` arithmetic means over five million warmed
allocation/free pairs are:

| Request / live batch | Cached-slot cycles | Prior active-return cycles |
|---|---:|---:|
| 64 / 1 | 105,125,141 | 192,701,900 |
| 64 / 1,024 | 153,735,603 | 163,513,440 |
| 16,384 / 16 | 480,103,016 | 487,665,407 |
| 32,768 / 16 | 481,664,992 | 484,497,021 |

In the same measurement session, the 64-byte/batch-1 workload used 144.1
million cycles with the system allocator, 144.2 million with mimalloc, and
253.2 million with jemalloc. At batch 1,024 those values were 311.4, 311.6, and
289.2 million cycles. Nalloc is ahead in both narrow cases, but this is one
single-thread no-payload-touch workload, not a general allocator ranking.

The GCC public bodies are 252 bytes for `malloc` and 164 bytes for `free`; the
common hit paths have no stack frame. Exact ELF `.text` is 92,220 bytes,
`.tbss` is 448 bytes, and `.bss` is 1,224 bytes. The whole `size` text column,
which includes other executable-related sections, is 117,393 bytes. TCMalloc
was not installed. Complete commands, raw counters, rejected alternatives, and
limitations are in
[`benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-prepared-slots-wsl2-aarch64.txt).

An immediate follow-up measures every generated C40 class boundary at live
batches 1 and 16 against the same-session system allocator, jemalloc, and
mimalloc. Nalloc uses fewer cycles than the best alternative at all 40 batch-1
sizes, by 12.7--63.7%. This shows that the repeated cached hit remains cheap
even for upper classes: payload size does not itself lengthen that path.

Batch 16 gives a different result. Nalloc beats the best alternative only at
1,792 bytes, by 1.7%; jemalloc is best at 38 of the 40 sizes. Nalloc remains
ahead of the system allocator and mimalloc through 14,336 bytes, but its first
large cliff appears at 2,048 bytes, where the generated slab shape drops from
at least 16 slots to 12. At 16,384 bytes and above, a slab holds one slot and
nalloc also falls behind the system allocator and mimalloc. The counters track
repeated small-slabs transitions as slot count falls, not the arithmetic
allocation hit. The next optimization must therefore prepare enough upper-
class allocation capacity per transition or make a transition substantially
cheaper; it must not add lifecycle or regime branches to the common hit.

The complete 320-row counter matrix, commands, scope, and limitations are in
[`benchmark-results/2026-08-25-preload-size-class-matrix-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-preload-size-class-matrix-wsl2-aarch64.txt).

The subsequent capacity checkpoint removes the generated per-page penalty
without changing the hot path or structural ceilings. Shapes now hold 64
objects at 2 KiB and four at 32 KiB. Battery-bounded diagnostics reduce median
FIFO cost at those endpoints and match jemalloc in a mixed upper-small batch;
batch-one page-touch runs show no Linux RSS or fault increase from untouched
prepared pages. Variability is too high for an allocator-wide ranking, and
Windows commit charge remains an explicit gate. A deterministic sparse-
lifetime stress exposed owner exhaustion with the wider shapes; production now
uses its existing transition-only sparse fallback at the hard eight-chunk
ceiling, so free published slots are consumed before allocation fails. See
[small-shape-capacity.md](small-shape-capacity.md).

The final 403-test development, 402-test ASan+UBSan, and 402-test TSan suites
pass. Dependency-aware clang-tidy, clang-format, dependency-free Release,
MinGW Windows x64, and GCC/Clang Release assembly gates also pass.

## Upper-small remote transition

Cached-slot exhaustion now tries `slab[class]` isolated remote-return words
before entering general reuse/refill policy. The cold
helper checks at most four words, acquire-detaches pending returns, merges them
into owner-local availability, and consumes one slot. This is the same consume
principle as the common hit: the slab anchor was published earlier, so
exhaustion should consume data routed to that anchor
before reconstructing broader policy state.

Older-slab discovery remains owner-only and bounded, but advances across known
immutable slab spans instead of re-probing every interior page descriptor. The
requested page budget and 4,096-page ceiling are unchanged; physical metadata
inspections are no greater, while proven cursor coverage may exceed the budget
by at most 31 pages and can require one inspection for a canonical 32-page
slab. Remote free remains one release OR and never writes the owner's active or
local line.

The focused active-return cycle is 23.3 ns versus 93.9 ns through the former
general transition. An exact Release A/B of the separate-process 32-KiB,
batch-64 producer/consumer case falls from 252.264 to 129.754 ns/pair. A
separate current allocator matrix records 112.462 ns/pair for nalloc and
227.679 ns/pair for jemalloc. These are medians of five short WSL2 AArch64
samples and establish this workload only.

The changes add 576 `.text` bytes over the 91,100-byte pre-change DSO. Current
`.text` is 91,676 bytes; public `malloc`/`free` remain 468/164 bytes, TLS remains
472 bytes, and `.bss` remains 1,160 bytes. No metadata layout, payload access,
lock, common-hit atomic, or OS operation changes. A cached remote-free TLS route
was rejected after measuring slower than arithmetic routing while adding about
700 `.text` bytes. Full protocol, memory ordering, and raw evidence are in
[remote-polling.md](remote-polling.md).

## Shared variable-page epoch

The public `malloc` body maps a failed small-class lookup to a page count and
attempts one 24-byte `(next page, remaining pages, container, reuse head/tail,
live)` record for every request through the 1 GiB ceiling. It does not branch on
medium versus large before that attempt. Zero TLS naturally has an exhausted
container reference, so first use and ordinary exhaustion share the out-of-line
transition without testing registration state.

The active hit consumes exact pages, publishes one external slot-range
descriptor, and reconstructs the address. If the described range ends at the
active cursor, same-owner free rewinds it and retires the descriptor. Older
local returns set one owner-only returned-start bit; remote frees perform one
release OR. Neither route reads payload, and returned starts are not inspected
while the validated active tail can satisfy a request.

Policy classification matters only after exhaustion. The default medium route
passes a 2 MiB target to the common container transition; the large route passes
16 MiB. The generated 1 MiB ceiling remains the request cutover, not a backing
target. The transition raises the target to the request size, selects the
generated extent class, and inspects at most four owner candidates. Containers leave
and re-enter an owner-only FIFO queue, so consumed containers cannot repeatedly
hide older reusable containers outside the bounded window.

Removing the distinct ordinary-chunk medium state reduces `nalloc_thread` to
448 bytes. The later per-class cursor checkpoint keeps that core unchanged but
brings the Linux adapter's complete TLS to 1,432 bytes. The former fixed-stride
medium, fixed-slot large, exact-extent, and isolated-chunk medium results remain
historical experiment evidence only. Current mechanism, target-sweep, RSS, and
fairness evidence is in [medium-slots.md](medium-slots.md); reusable primitives
remain in [slab.md](slab.md).

## Single exhaustion dispatcher and Release reachability

The small fixed-slot and variable-page cursor fast paths remain deliberately
different. On a hit, neither pays a regime branch. After a miss, one allocator
transition consumes any already-published small backing-bitmap or remote-return
capacity and registers zero-default TLS once if necessary. Only if that state is
also exhausted does it normalize zero and form a canonical eight-byte route.
The class computed by `malloc` directly forms a small route; a sentinel request
is rounded to pages and compared with the compile-time default medium ceiling.
Neither case re-enters the general size/alignment classifier. The shared slow
dispatcher trusts this canonical route, makes one small-versus-page decision,
and selects the 2-MiB or 16-MiB target before medium and large join the same
variable-slot transition. It never retries either already-failed public fast
path or validates route structure a second time.

Zero is now a defined input to the active-table mapper and selects class zero.
The true transition alone normalizes it to one byte before creating an
allocation. Therefore ordinary `malloc` hits do not carry a separate effective
size solely for a possible later miss. The sentinel itself proves that page
rounding sees a nonzero request above the small ceiling. Process bootstrap
always installs the generated default policy, and a compile-time assertion plus
an exhaustive comparison against both policy records proves the direct
class/page route constructors at the one-GiB production ceiling.

The former second general allocator transition and the standalone size-remapping
small slow/transition entry points are deleted. Small/large mechanism result
codes retain a compile-time-proved common prefix and use one compact conversion
instead of two outcome switch trees. No metadata layout, TLS byte, atomic,
lock, OS call, payload access, ownership rule, or memory order changes.

Release builds with GNU or Clang give the reusable static core function/data
section granularity; only the Linux shared adapter applies section garbage
collection. This removes internal validation, lifecycle, reclamation, and
reference-mechanism sections that the constrained DSO cannot call, without
removing those independently tested components from `nalloc_core`. Link-time
discard is a final footprint guard, while obsolete allocation wrappers remain a
source-deletion requirement.

Against commit `c5c8fd8`, GCC Release `.text` falls from 92,636 to 67,132 bytes
(-25,504, -27.5%) and Clang falls from 98,860 to 70,668 (-28,192, -28.5%). GCC
public `malloc`/`free` remain 468/164 bytes; `.tbss` remains 472 bytes and `.bss`
remains 1,160 bytes. The shared GCC exhaustion dispatcher is 180 bytes. The
three-sample, unpinned, battery-bounded comparison is smoke evidence only. Nalloc
records the lowest median in three of four selected cases; jemalloc is lower at
the 2-KiB FIFO case (8.802 versus 9.649 ns/pair). This is not an allocator
ranking or a stable regression baseline. Raw commands, section/symbol sizes,
samples, and limitations are in
[`2026-08-29-shared-slow-code-size-final-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-shared-slow-code-size-final-wsl2-aarch64.txt).

The subsequent canonical-route trim leaves GCC/Clang `free` unchanged and
reduces the GCC 64-byte `malloc` hit, including `ret`, from 40 to 39 AArch64
instructions; Clang remains at 36. GCC `malloc` falls from 468 to 416 bytes,
while Clang remains 364 bytes. The allocator transition falls from 812 to 692
bytes with GCC and from 700 to 580 with Clang. Removing trusted-route
validation reduces the shared slow dispatcher from 180/164 to 148/136 bytes.
Total DSO `.text` falls another 224 bytes with GCC and 160 with Clang; TLS, BSS,
metadata, synchronization, VM, and payload-access behavior are unchanged.

A five-sample 64-byte batch-one run retires 5,004,389 fewer instructions over
5,000,000 pairs, almost exactly the one-instruction `malloc` reduction. Short
transition-heavy 2-KiB and 36-KiB FIFO probes also retire fewer instructions
and branches. Their elapsed-time samples are battery-bounded and unpinned, so
they are smoke evidence rather than a stable latency claim. Commands, complete
counters, assembly sizes, and limitations are in
[`2026-08-29-canonical-route-instruction-trim-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-canonical-route-instruction-trim-wsl2-aarch64.txt).

The next exhaustion trim removes the allocator transition's preview of
`nonempty_word_mask`. Cached exhaustion now enters the bitmap batch transition,
which performs the only backing-availability test. A nonempty refill therefore
does not repeat a load/branch; true local exhaustion pays one noinline call
before remote drain or slab selection. The common cached-slot hit and its
public `malloc` body are unchanged. GCC reduces the transition from 692 to 660
bytes and total DSO `.text` from 66,908 to 66,876 bytes. Clang reduces the
transition from 580 to 572 bytes while total `.text` remains 70,508 bytes.

Over three one-million-pair 2-KiB FIFO counter runs, the new shape consistently
retires about 17,667 fewer instructions and 8,831 fewer branches, so the saved
nonempty-refill check exceeds the extra true-exhaustion call in that workload.
Five short elapsed samples at 2 KiB and 64 bytes also have lower medians, but
remain battery-bounded smoke evidence. Deleting transition-only zero
normalization was also tested: it is semantically unnecessary for small routes,
but enlarged the Clang transition through less favorable generated control
flow, so the smaller cross-compiler representation retains it. Raw commands,
samples, assembly sizes, and limitations are in
[`2026-08-29-single-bitmap-exhaustion-check-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-single-bitmap-exhaustion-check-wsl2-aarch64.txt).

## Single production aligned-allocation boundary

The production `aligned_alloc` and `posix_memalign` entry points now validate
only their distinct ABI rules. Both then call one trusted, out-of-line helper
that owns zero-size normalization, the production size/alignment ceilings,
thread registration, allocation, and prepared return routing. It returns a
payload address directly, with zero denoting the only remaining public error,
`ENOMEM`. This avoids an output-pointer/status pair and its stack traffic.
Malformed calls return before registration or allocator mutation, and
`posix_memalign` still leaves its output unchanged on every failure.

The reusable explicit-context aligned APIs remain defensive and independently
tested. The production DSO no longer reaches their two near-identical wrappers,
so section collection removes them. The API tests and focused Google Benchmark
are named for the production API rather than preload deployment; only the ELF
interposition workload retains `preload` terminology.

Relative to the preceding single-bitmap-exhaustion state, GCC Release `.text`
falls from 66,876 to 66,620 bytes and Clang from 70,508 to 70,092 bytes. TLS,
BSS, read-only data, metadata, synchronization, VM, and payload-access behavior
are unchanged. Across one million fixed iterations, all three `aligned_alloc`
allocation/free cases retire about six fewer instructions per iteration. All
three `posix_memalign` cases are instruction-neutral within roughly 0.001
instruction per iteration; branch-count differences are likewise process
startup noise. An initially shared status-plus-output helper was rejected
because it added about two instructions to aligned allocation and five to
POSIX allocation per iteration. Short elapsed samples are recorded only as
current-state benchmark hooks, not comparative latency evidence. Commands,
symbol sizes, counters, and verification are in
[`2026-08-29-production-aligned-api-boundary-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-production-aligned-api-boundary-wsl2-aarch64.txt).

## Closed internal result paths

The production refill graph no longer carries two-field result values through
helpers whose VM status cannot vary. Small candidate read/select helpers return
only `nalloc_small_slab_outcome`; the refill boundary adds the invariant
`NALLOC_VM_OK` status once. The candidate-head read is a `bool`, and the former
file-local result constructor is gone. This changes neither the candidate-chain
validation pass nor its failure-atomic publication rule.

The dispatch boundary already proves at compile time that the small, large, and
allocation outcome prefixes are identical. It now copies the two returned
fields directly instead of clamping the trusted mechanism outcome. Other closed
translations use their exact generated/declared enum geometry:

- slab-to-small promotes only `NO_CAPACITY` and `INVALID`;
- metadata-to-arena and metadata-to-large use compile-time-asserted offsets;
- arena-to-small, owner-domain-to-small, and arena-to-slab use complete 7-,
  14-, and 7-byte read-only tables.

Those 28 source bytes add 24 bytes of linked GCC read-only data and 32 bytes
with Clang because of section layout. They add no mutable metadata, TLS, BSS,
atomics, locks, OS calls, payload accesses, or normal malloc/free hit work.
Inputs are exact results from the named internal mechanisms; public and
independently callable validation boundaries are unchanged.

The former `*_result_make` vocabulary is gone. Most result returns are plain C
compound literals. Five translation units retain a narrowly used `*_pack`
function only where it reduces Clang's repeated two-byte return sequences; no
pack symbol or call remains in either Release DSO. Applying compound literals
indiscriminately left GCC unchanged but grew Clang `.text` to 69,548 bytes.
Keeping packing points only in allocation dispatch, extent-pool bootstrap,
metadata transactions, process bootstrap, and four small registration/refill
returns reduces Clang to 69,228 bytes. Direct literals remain in page-slot mechanism,
node-pool bootstrap, retention, and slab creation because a pack point there
was neutral or larger.

Against commit `1bb3629`, GCC Release DSO `.text` falls from 66,620 to 66,172
bytes and Clang from 70,092 to 69,228 bytes. Including the read-only tables,
mapped text-plus-table bytes fall by 424 and 832 respectively. GCC/Clang public
`malloc` and `free` remain 416/164 and 364/188 bytes respectively; TLS remains
472 bytes and BSS remains 1,160 bytes. GCC's slab refill transition falls
from 2,728 to 2,632 bytes, the dispatch slow path from 148 to 116 bytes, and
slab creation from 900 to 872 bytes. Clang's small-class transition falls from
900 to 604 bytes, thread registration from 232 to 196 bytes, and allocation
slow dispatch from 136 to 104 bytes.

Fixed 100,000-iteration counters show the ordinary slab refill about
three instructions shorter. Reordering and consuming eight candidates retires
about 100 fewer instructions per benchmark iteration with unchanged branches.
The upper-small remote-drain transition trades about one extra instruction for
three fewer branches. These are focused instruction-shape checks, not elapsed
allocator rankings.

Rejected alternatives are part of the result. Forced outlining saved more GCC
text but added about five instructions to an ordinary refill and roughly 32 per
selected candidate. A shared two-pass source loop enlarged Clang and added
about 13 instructions per candidate. Whole-program IPO reduced GCC/Clang text
by about 9.3%/2.5%, but the bounded GCC 64-byte batch-64 median regressed about
14%; keeping only the public allocator translation unit out of IPO still added
about 0.52 retired instructions per pair and produced a slower noisy median.
Large-transition validation splits and cold helper outlines also failed the
cross-compiler text gate. Raw sizes, counters, commands, rejected experiments,
and verification are in
[`2026-08-29-closed-result-code-reduction-wsl2-aarch64.txt`](../../benchmark-results/2026-08-29-closed-result-code-reduction-wsl2-aarch64.txt).

## Contiguous small slots and registered free routing

The complete comparison matrix exposed four losses with one common cause:
batched small allocation repeatedly rebuilt byte-sized slot batches even when
the backing bitmap already described a long sequence. The bitmap mechanism now
publishes that sequence as `{first_contiguous_slot, contiguous_slot_count}`.
The owner consumes it with byte arithmetic until count reaches zero. A first
sequence shorter than four slots uses the 21-ID fallback so fragmented state
still receives bounded batching instead of one transition per slot. This
selection rule is internal to the fixed-slot bitmap representation; slab
density, reuse, remote drain, and size classes remain separate policies.

The change contract is:

- The local-bitmap owner exclusively mutates cached IDs, the contiguous
  sequence, backing words, and their summary. These disjoint representations
  contain at most 256 slots in four words. The fallback inspects at most four
  words and extracts at most 21 IDs; a sequence contains at most one 64-slot
  word. Local metadata remains one 64-byte, 64-byte-aligned external record.
- Cached recycle retains its original count/pop path. Contiguous consume adds
  one exhaustion branch and two byte updates. Local return remains a cached
  push or one backing-word set. Neither path performs an atomic, lock, OS call,
  global mutation, payload access, or structural validation.
- Remote writers and memory ordering are unchanged: one release OR reaches the
  isolated remote record, and the owner acquire-exchanges it before merging
  bits into the backing bitmap. Ownership transfer and canonical validation
  account for cached, contiguous, backing, and remote sets before retirement.
- Reservation, commitment, descriptor-last publication, remote return, drain,
  discard, decommit, and release are unchanged. The transition moves already
  published owner-local bits between disjoint representations and has no
  fallible operation or rollback state.

A registered `free` that misses the bound recent-slab lane derives the page from
the established process geometry and loads its descriptor once. A slab
descriptor supplies the class cursor; a slot-range descriptor can rewind the
variable cursor directly when its page equals the cursor frontier. The general
route receives that already loaded descriptor on a miss and does not reload or
reclassify it. The C `free` contract supplies an exact live allocation base;
registration established the fixed-window geometry; allocation published the
descriptor before returning the pointer. The unregistered/foreign boundary
retains defensive process-ready and ownership checks. No payload byte is
accessed.

Against the untouched starting DSO, 11-repetition medians improve 64-byte FIFO
batch-64 by 14.7%, 64-byte LIFO batch-64 by 10.0%, mixed-small FIFO by 5.2%,
2-KiB FIFO by 13.7%, touched 2-KiB batch-1 by 2.6%, and mixed-lifetime small by
9.5%. The 64-byte batch-1 median moves from 3.893 to 3.934 ns/pair (+1.1%),
inside the observed run spread. In the final five-repetition comparison,
nalloc has the lowest median in all 22 cases; the former four losses become
7.5%, 11.0%, 4.9%, and 14.8% leads over the best available alternative.
TCMalloc was not installed.

GCC Release `.text` grows from 65,628 to 66,300 bytes (+672, 1.02%); Clang
grows from 69,916 to 70,572 bytes (+656, 0.94%). GCC `malloc`/`free` are
456/212 bytes and Clang are 396/236 bytes. AArch64 inspection shows no call or
atomic on either cached or contiguous allocation hits. The 64-slot primitive
median is 155 ns per complete allocate/return batch, one-slot recycle is
1.93 ns, and an alternating 128-slot fragmented batch is 427 ns. Raw commands,
DSO hashes, samples, faults, RSS, and the full result matrix are recorded in
[`2026-08-30-small-slots-final-ab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-slots-final-ab-wsl2-aarch64.txt),
[`2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-preload-full-after-small-slots-wsl2-aarch64.txt),
and
[`2026-08-30-small-slot-sequence-wsl2-aarch64.txt`](../../benchmark-results/2026-08-30-small-slot-sequence-wsl2-aarch64.txt).
The final 422-test development, 421-test ASan+UBSan, and 421-test TSan suites
pass, as do dependency-aware clang-tidy, clang-format, the dependency-free GCC
Release build, the MinGW Windows x64 cross-build, and GCC/Clang Release
assembly and footprint gates.

## Lazy class cursors and exact variable frontier

The current entry path replaces the one selected small entry with 40 lazily
bound class cursors. A cursor contains the packed payload base/stride, a direct
pointer to its separate owner-local bitmap, and the reciprocal/extent fields
needed by return. Zero initialization leaves the pointer null, so an unused
class performs the normal failed consume and enters class preparation without a
registration branch. Exhaustion rebinds only that class. The underlying
pointer-free C40 slab-reference table and its non-small sentinel remain the
portable policy state; the allocator cursor table has exactly 40 entries and no
sentinel.

Small classification uses arithmetic through 512 bytes and a generated
256-byte, 128-byte-granularity table above that point. The map won all nine
alternating mixed-small A/B pairs, with a 5.258-ns median versus 5.496 ns for
the arithmetic form. It reduced `.text` by 32 bytes and added 264 bytes of
`.rodata` including section alignment.

For registered non-small free, the already loaded `SLOT_RANGE` descriptor and
exact current frontier are sufficient to restore the variable cursor. An
exhausted record has frontier page ID zero, which fixed geometry never returns
as live payload, so the previous container-reference check was redundant. The
operation uses ordinary owner-local stores, retires only external metadata, and
falls back to owner-local or remote returned-start bits on a frontier miss.

The final GCC/AArch64 DSO sections are 84,172 bytes `.text`, 1,878 bytes
`.rodata`, 1,432 bytes `.tbss`, and 1,224 bytes `.bss`; public `malloc`/`free`
are 632/480 bytes. Clang 22 emits 89,932 bytes `.text`, 1,856 bytes `.rodata`,
the same TLS/BSS, and 480/448-byte public symbols. Inspection of both compilers'
common cursor and exact variable-frontier paths finds no call or atomic
instruction; Clang calls only after a small cursor/class preparation miss.

In seven 20-million-pair samples, nalloc records 4.206 ns for 64-byte batch-one
and 4.965 ns for mixed-small FIFO, versus TCMalloc's 6.225 and 5.333 ns. Nine
50-million-pair 128-KiB batch-one samples record 5.755 ns for nalloc versus
5.952 ns for TCMalloc and 12.062 ns for the system allocator. These are narrow
steady-state allocation/free comparisons, not allocator-wide rankings. Raw
evidence is in
[`2026-09-02-cursor-routing-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-cursor-routing-final-wsl2-aarch64.txt),
[`2026-09-02-size-class-map-ab-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-size-class-map-ab-wsl2-aarch64.txt),
and
[`2026-09-02-variable-frontier-final-wsl2-aarch64.txt`](../../benchmark-results/2026-09-02-variable-frontier-final-wsl2-aarch64.txt).

## Next performance checkpoints

The process-isolated comparison harness now supplies prepared FIFO/LIFO,
payload-touch, mixed-lifetime, producer/consumer remote-free, and multithread
local modes plus a fixed system/nalloc/jemalloc/mimalloc/TCMalloc matrix. Its
contract and metric limitations are in
[preload-comparison.md](preload-comparison.md). The complete synthetic matrix
has optimized five-repetition results; the following application, counter, and
working-set measurements remain gates.

1. Stabilize variable-page remote reuse so warmed medium and large workloads do
   not intermittently materialize retained pages. Reject a policy that improves
   latency by worsening the combined RSS/fault objective.
2. Add application traces and contention/cache-to-cache counters on capable
   hardware; the synthetic remote and 2/4/8-thread rows are complete.
3. Extend cached capacity/representation evidence with randomized and
   realistic size and lifetime distributions; retain a class-specific variant
   only when both cycles and metadata working set justify it.
4. Measure variable-slot large containers at cached hit, exhaustion, inactive
   reuse, cross-thread return, RSS, and fault boundaries. Compare exact-size
   containers with the current `max(request, 16 MiB)` backing policy and tune
   only with cycle and physical-working-set evidence. The batch-one owner-LIFO
   subcase is complete; rollover, non-LIFO batches, inactive reuse, RSS, and
   fault evidence remain.
5. Continue entry-path specialization only when cycles and DSO `.text` both
   justify it; retired-instruction reduction alone is insufficient.

## Next compatibility checkpoints

1. Add allocation-free bootstrap contention fallback and loader-order tests.
2. Add reliable TLS teardown, owner abandonment, and bounded background/manual
   reaping for thread churn.
3. Define foreign-allocation handoff without `dlsym()` recursion.
4. Add `fork()` prepare/parent/child state handling and teardown tests.
5. Expand GNU/Linux compatibility symbols only when identical child workloads
   demonstrate they are required.
