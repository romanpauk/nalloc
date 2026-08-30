# nalloc development rules

These rules apply to every change in this repository. The detailed allocator
contract remains in `docs/architecture.md`. `docs/roadmap.md` owns phase status,
acceptance gates, and deferred work. Focused mechanism decisions and measured
baselines remain under `docs/implementation/` and `docs/experiments/`. Do not
duplicate or weaken those documents here.

## Design before implementation

For a substantial mechanism, policy, hot-path, VM, or ABI change, establish
this change contract before editing production code:

```text
mechanism and policy owner:
mutation and cache-line ownership:
input dimensions and production ceilings:
common-path atomics, locks, OS calls, and payload accesses:
worst-case time and metadata/code-size budget:
publication, failure atomicity, and rollback owner:
focused correctness, scaling, assembly, and footprint evidence:
```

Keep the contract in the working plan or change summary. Update the relevant
architecture or implementation document when the change alters an invariant,
geometry, ownership boundary, memory ordering, capacity, failure policy, or
accepted performance tradeoff. Do not implement across roadmap phase boundaries
unless a small experiment is necessary to decide the current boundary.

Trace the complete affected lifecycle before changing it. Include reserve,
commit, initialize, publish, allocate, local return, remote return, drain,
retire, discard, decommit, and release where applicable. Do not repair one
stage with an opposing mutation or hidden fallback in another.

## Naming discipline

- Name data and mechanisms by what they are, not by a temporary lifecycle
  condition, preparation stage, validation status, storage location, or calling
  path.
- Do not introduce a synonym for an existing concept. In particular, do not
  rename the same concept through words such as `active`, `current`, `prepared`,
  `selected`, or `ready`.
- A new architectural noun is allowed only when its distinction from every
  existing noun can be stated in one precise sentence. If it cannot, reuse the
  existing term.
- Prefer direct names: `slab[class]`, `reuse_queue`, `remote_poll_page`.
- Avoid generic generated-code names such as `result`, `candidate`, `unit`,
  `context`, `state`, `manager`, `handler`, `checked`, and `unchecked` unless
  that word expresses a necessary domain distinction.
- Do not expose an implementation detail in a mechanism name. For example, the
  storage location of `remote_poll_page` does not make it an "active-owned"
  mechanism.
- Before adding a public/internal type, file, field, or function-name family,
  list the proposed vocabulary in the change contract. For a naming change
  spanning multiple files, obtain user agreement on that vocabulary first.
- During review, reject any new noun that duplicates an existing concept or
  requires explaining that two names mean the same thing. If two names mean the
  same thing, the change is not ready.

## Payload and metadata invariant

- Never store allocator metadata or allocator pointers in user payload pages.
  This rule includes freed objects. Never use a freed object as an intrusive
  freelist node, encoded link, bitmap host, or temporary allocator scratch.
- Normal allocation and deallocation bookkeeping must not read or write payload
  bytes. Payload access is allowed only for user-visible behavior such as
  `calloc`, `realloc`, or an explicitly enabled debug fill.
- Keep immutable/read-mostly, owner-local mutable, shared remote-return, and
  cold VM/page-management metadata in their designated external regions.
- Decommitting payload must preserve enough external metadata to validate and
  manage the allocation lifecycle safely.
- New layouts need compile-time size and alignment assertions plus a stated
  byte cost at their production ceiling.

## Ownership and hot-path gate

- Organize production mechanisms as prepare, consume, and transition epochs.
  A cold/slow boundary validates and normalizes inputs, completes fallible work,
  and publishes enough stable state for repeated operations. The owner then
  consumes that state with unchecked bounded arithmetic until an explicit
  exhaustion, generation, ownership, or lifecycle signal transfers control to
  an out-of-line transition. Do not repeat structural/canonical validation on
  every operation inside a prepared epoch.
- Prepared state may be compact IDs, fixed bases, masks, reciprocals, or direct
  metadata pointers. Prefer the smallest representation that wins measured
  cycles and dependency depth without unacceptable TLS, metadata, or `.text`
  growth. Never put prepared state in payload pages.
- Per-request classification such as size-to-class and pointer-to-page routing
  is not structural validation. Make it deterministic arithmetic or a compact
  lookup, and do not use it as an excuse to revalidate already prepared
  geometry, ownership, or policy. State that shared writers can change requires
  an atomic/versioned protocol rather than an unchecked owner epoch.
- Every mutable field has one named owner or an explicit shared protocol.
- A cache line modified by local allocation or same-owner free normally has one
  writer thread. Do not place another thread's mutable hot state on that line.
- Remote writers modify only deliberately shared, isolated remote-return state.
  They must not modify the owner's local bitmap or active-slab line.
- The normal local allocation and same-owner free paths contain no lock, atomic,
  global mutation, OS call, tree, hash lookup, or payload bookkeeping access.
- The normal remote-free path should require one atomic bitmap operation and no
  payload access. Stronger ordering or additional shared writes require a
  correctness argument and benchmark evidence.
- Production page acquisition, ownership transfer, and reclamation do not use
  mutexes or spinlocks and never poll a transition owned by a paused thread.
  Skip unavailable transitions and preserve system-wide progress. VM calls and
  page faults may block in the OS and must be reported outside this guarantee.
- The implemented locked page-pool shard and exact shared directory are
  reference/oracle mechanisms only. Do not build production descriptor or
  allocator policy on top of their lock.
- State the memory-order argument for every new atomic operation. Do not default
  to sequential consistency.
- Keep slow validation, refill, drain, VM, and reclamation paths out of line
  where this reduces hot `.text`. Cache-line alignment is deliberate, not a
  default applied to every structure.

## Language, arithmetic, and representation

- Production mechanisms and policy use portable C17 and do not allocate through
  the public C or C++ allocation APIs.
- Keep the C++17 layer narrow. Allocator code does not use RTTI, STL containers,
  iostreams, hidden allocation, or exceptions. Only the isolated throwing
  `operator new` adapter may enable exceptions. Tests and benchmarks may use
  full C++.
- Represent addresses and address ordering with unsigned `uintptr_t`, not signed
  `intptr_t`. Signed overflow is undefined and does not prevent overflow.
- Use checked add, multiply, align, range-end, and bounds operations at
  initialization, API, foreign-pointer, and other untrusted boundaries. An
  unchecked hot helper is allowed only after its preconditions are established
  and tested by a checked boundary.
- Prefer strong compact IDs and arithmetic address reconstruction over stored
  pointers. Keep the invalid all-ones ID sentinel and range limits explicit.
- Do not rely on signed overflow, pointer overflow, oversized shifts, narrowing
  conversions, native object serialization, or implementation-defined layout.
- Prefer arithmetic, small generated tables, and bitmaps over pointer-heavy
  trees, linked structures, and large branch chains.

## Complexity, footprint, and policy separation

- Name every independently growing dimension and its production ceiling. Fixed
  capacity does not make a quadratic algorithm acceptable.
- Do not add nested scans over independently growing collections, repeated
  linear lookup inside a loop, or growing-prefix validation without explicit
  worst-case justification and scaling evidence.
- Reuse existing geometry, ID, bitmap, VM, and checked-arithmetic mechanisms
  when their ownership and failure semantics match. Extract repeated mechanism,
  not allocator policy or speculative framework.
- Keep mechanisms allocation-free and policy-neutral where the architecture
  requires it. Size classes, density preference, retention thresholds, NUMA
  placement, and drain thresholds belong above their mechanisms.
- Record metadata bytes per governed payload unit and production `.text` growth
  for a new mechanism. Template specialization is by size class, never by
  arbitrary user type, and requires binary-size evidence.
- Treat executable size, metadata working set, page faults, RSS, cache-line
  invalidations, TLB behavior, and physical-page density as performance
  outcomes alongside operations per second.

## VM and publication discipline

- Keep virtual reservation, metadata commitment, payload commitment, logical
  free, retention, discard, decommit, and release as distinct states.
- One transaction owns validation, mutation, commitment, publication, and
  rollback for a state transition. Publish complete initialized metadata only
  after all fallible prerequisites succeed.
- Do not read or write metadata pages before the owning transaction has
  committed them. Before closing or decommitting a metadata record, remove every
  published reference that can select it.
- Failure injection must cover each fallible VM step. Rollback may undo only
  resources acquired by that transaction. Preserve cleanup ownership when an OS
  release operation itself fails.
- OS work is never hidden inside a search predicate or normal allocation path.
  Batch VM operations and expose retention/reclamation choices to policy.

## Required evidence

Tests prove behavior. Benchmarks, assembly, structural assertions, and binary
reports prove cost. Choose evidence in proportion to the change:

- Add focused GoogleTests with each production mechanism. Exercise empty,
  single, representative, boundary, invalid, corrupted, and production-ceiling
  cases as applicable.
- Compare bounded state machines and search structures with an independent
  model under deterministic randomized operations.
- Concurrency tests cover same-owner use, remote returns, drain races, thread
  exit, ownership transition, and the stated memory ordering as applicable.
- VM transactions use a fake backend and test failure before every publication
  point, rollback, and cleanup failure.
- Add or update a Google Benchmark for each new or materially changed hot
  mechanism. Include representative and adversarial/ceiling cases.
- Performance numbers come only from optimized unsanitized builds. Debug and
  sanitizer results are correctness evidence, never latency baselines.
- Inspect GCC and Clang hot-path assembly when accepting an abstraction. Record
  `.text` deltas and relevant object/layout sizes with the benchmark result.
- Keep raw benchmark environment, commands, compiler versions, repetitions, and
  results under `benchmark-results/`. Do not present a hypothesis as a measured
  allocator-wide result.

Prefer focused checks during development. Before handing off a substantial
slice, run the relevant development tests, `git diff --check`, clang-format,
dependency-aware clang-tidy, and the appropriate sanitizer. Run TSan for shared
state changes. Verify the dependency-free build and Windows cross-build for
portable production code. Build benchmarks with the `benchmark` Release preset.
Report exactly what ran and do not claim an unrun gate.

## Review questions

Before declaring a slice complete, answer the questions that apply:

1. Where does every new byte of metadata live, and can payload decommit remove
   it?
2. Which thread or transaction writes each mutable cache line?
3. What does the local allocation, local free, and remote free path pay?
4. Which arithmetic precondition makes each unchecked operation safe?
5. What are all production ceilings and the worst-case time and byte cost?
6. Can any failure expose partial state or lose cleanup ownership?
7. Did the change duplicate a mechanism or leak policy into one?
8. Do maximum-capacity tests, optimized benchmarks, assembly, and footprint
   evidence make a regression visible?
9. What prepares the repeated path, what exact signal ends that prepared epoch,
   and does the consumer perform any validation that belongs at preparation?

If a relevant answer is unknown, the change is not ready to merge.
