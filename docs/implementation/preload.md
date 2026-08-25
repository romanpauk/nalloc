# Phase 7 Linux preload bootstrap

Status: initial constrained `libnalloc.so` checkpoint implemented, 2026-08-25

## Change contract

Mechanism and policy owner:

- `nalloc_process_runtime` is the reusable, allocation-free composition
  mechanism for one geometry, ordinary node pool, large pool, and immutable
  allocation contexts.
- The Linux preload adapter owns singleton publication, TLS registration, C ABI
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
- Each registered thread exclusively mutates its 416-byte initial-exec TLS
  state. Existing isolated remote-return records remain the only shared slab
  free target.
- The process composition root lives in the DSO's private data mapping. Node,
  geometry, and allocation metadata remain in their existing separately mapped
  guarded regions. Nothing is added to payload pages.

Input dimensions and production ceilings:

- The first DSO is Linux-only and startup-preload-only.
- One process runtime is 1,024 bytes on the supported 64-bit ABI. Each thread
  adds 416 bytes of TLS state.
- The 4-KiB G1 bootstrap commits exactly 404 KiB of external allocator
  metadata: the 12-KiB geometry root, 120-KiB node pool, 256-KiB registry
  plane, one 4-KiB registry commit-state page, and 12-KiB large pool. It commits
  no payload page.
- At most 4,095 simultaneously registered owner domains are available. The
  current checkpoint does not recycle slots automatically when threads exit,
  so its process-lifetime registration ceiling is also 4,095.
- Allocation requests use the existing one-GiB maximum and fixed geometry
  profile fallback.

Common-path atomics, locks, OS calls, and payload accesses:

- After TLS registration, local `malloc` reaches the existing allocation path
  with no singleton atomic, lock, or OS call on an active-slab hit.
- Same-owner `free` first performs an arithmetic payload-window ownership check,
  then uses the existing metadata-only route with no atomic, lock, OS call, or
  payload access. Cross-owner slab free retains its one release bitmap RMW.
- Bootstrap and first use of a thread are cold and may reserve/commit VM or use
  one relaxed slot-hint RMW. `calloc` and moving `realloc` access payload only
  for their specified user-visible semantics.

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
  storage in place. On a nested bootstrap failure it releases large-pool,
  node-pool, and geometry reservations in reverse ownership order. A failed OS
  release preserves the exact cleanup handle and reports cleanup-required.
- The preload singleton publishes `READY` only after the complete root is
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

## Next compatibility checkpoints

1. Add allocation-free bootstrap contention fallback and loader-order tests.
2. Add reliable TLS teardown, owner abandonment, and bounded background/manual
   reaping for thread churn.
3. Define foreign-allocation handoff without `dlsym()` recursion.
4. Add `fork()` prepare/parent/child state handling and teardown tests.
5. Expand GNU/Linux compatibility symbols only when identical child workloads
   demonstrate they are required.
