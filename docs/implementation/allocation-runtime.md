# Explicit-context allocation runtime

Date: 2026-08-25

Status: three-regime allocation/free dispatch and metadata-only usable-size
lookup implemented; normal-signature C symbols and implicit TLS remain deferred

## Boundary

`nalloc_allocation_runtime` is a 32-byte immutable composition root containing
only pointers to the existing small, medium, and large runtimes and one
generated allocation-policy record. Canonical construction proves that all
three regimes use the same geometry and VM backend and that small and medium
share the same ordinary-chunk pool. It adds no global, per-thread, per-page, or
per-allocation state.

The explicit caller still supplies a registered 416-byte `nalloc_small_thread`.
Its stable owner domain is also the medium owner and the large metadata
claimant. This preserves one ownership identity across all regimes without a
second TLS record.

This is an internal integration boundary, not a normal-signature allocator
API. It deliberately does not bootstrap process state, select TLS, interpose
`malloc`, or define loader/teardown behavior.

## Allocation

The trusted hot entry requires a canonical runtime, a registered thread,
nonzero size, power-of-two alignment, and nonnull output. It performs generated
policy routing inline. A small active-slab hit is:

```text
size/alignment -> class
active page ID
local bitmap word
ctz and clear
page/class address arithmetic
```

The class-routed slab helper avoids repeating size-to-class mapping after the
policy has already selected the aligned class. It is also the mechanism needed
by a later fixed-class C++ path. Failed active allocation, medium allocation,
and large allocation call shared out-of-line code.

Medium requests reuse the thread's existing ordinary-chunk claim cursor. Large
requests map to a generated zone, distribute stable owner tokens across that
zone's independent groups, and derive a bounded starting extent from the same
token. This is policy-level dispersion; it does not remove deliberate
contention when multiple threads actually claim the same group line.

The checked boundary validates complete contexts and normalizes size zero to
one byte. It rejects zero/non-power-of-two alignment and size or alignment
above the generated 1-GiB ceiling without changing output. Later
`aligned_alloc` and `posix_memalign` wrappers will impose their distinct C API
rules above this generic alignment-aware operation.

## Free and usable size

Valid-pointer free derives the dense page descriptor arithmetically and
dispatches on its low-bit kind tag. Slab free uses the existing same-owner
local return or isolated remote release RMW. Medium free uses its stable-owner
return protocol, and large free claims the shared extent lifetime directly.
Null is an OK no-op. No route reads or writes payload bytes; logical free does
not perform a VM operation.

The defensive free first proves that the descriptor metadata page is ready and
then invokes the regime's exact-base validation. It returns the existing
bounded `RETRYABLE`, `QUARANTINED`, or failure outcome rather than hiding it.
The eventual void C `free` wrapper must define retry/progress handling before
normal-signature export; this checkpoint does not silently lose a medium remote
return.

Usable-size lookup is a checked, metadata-only operation:

- slabs return the generated class stride after exact slot-start validation;
- medium runs return their committed page-rounded span after descriptor and
  versioned run-head validation;
- large extents return their committed page-rounded prefix after descriptor,
  partition, and versioned large-head validation.

The caller must synchronize allocation lifetime with usable-size inspection,
as required for any valid live-pointer query. Output remains unchanged on
failure. Slab liveness is a caller contract because reading an owner-local
bitmap from an unrelated thread would violate the one-writer design merely to
diagnose an otherwise invalid query.

## Ownership and progress

The dispatcher adds no lock, spin loop, atomic counter, cache line, pointer in
payload, or metadata field. It delegates mutation to existing mechanisms:

| Route | Common mutable state | Progress |
|---|---|---|
| Small allocation/local free | caller-owned active/local bitmap lines | bounded, no atomic |
| Small remote free | isolated remote bitmap word | one release RMW |
| Medium allocation/local free | stable owner arena and run head | bounded owner-local work |
| Medium remote free | target registry/run head | bounded lock-free publication |
| Large allocate/free | selected independent group and extent head | bounded lock-free claim/retire |

All VM calls remain on refill/allocation slow paths. A failed transaction
preserves its regime's exact rollback or quarantine ownership and changes the
user address only after complete publication.

## Verification and footprint

GoogleTest integration covers all three generated regimes, zero normalization,
aligned small requests, unchanged output on malformed input, null free,
interior pointers, page-rounded usable size, and cross-thread small/medium
free. Existing regime tests retain the protected-payload, transaction-failure,
contention, abandonment, and randomized model coverage below the dispatcher.

On the WSL2 AArch64 Release host, the composed small allocate/free benchmark
measured GCC medians of 12.9--14.3 ns across 16 bytes through 32 KiB. The
existing direct small-runtime routed lifecycle measured roughly 11.5--12.9 ns
in the adjacent run, so generated routing plus regime dispatch currently costs
about 1--2 ns on the stable cases. Clang medians were 14.4--16.7 ns in a noisy
run and must be rerun on a quiet host before using the difference as a gate.

Checked metadata-only usable-size medians were 109/155/170 ns with GCC and
106/147/170 ns with Clang for slab/medium/large examples. These deliberately
include complete context validation; they are not a proposed hot unchecked
`malloc_usable_size` cost.

The new dispatcher object contributes 548 bytes of normal and 1,632 bytes of
cold `.text` with GCC, or 1,336 bytes of normal and 948 bytes of cold `.text`
with Clang. GCC emits a 164-byte unchecked free dispatcher. AArch64 inspection
shows one arithmetic descriptor load and a compact kind branch before the
existing regime call; the benchmark object inlines policy mapping and active
bitmap allocation before its out-of-line refill edge.

Commands and raw observations are in
[`benchmark-results/2026-08-25-allocation-runtime-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-allocation-runtime-wsl2-aarch64.txt).

## Next boundary

Compose checked multiplication/zeroing for `calloc` and metadata-derived
`realloc`, including in-place capacity reuse and failure-preserving content
tests. Keep normal-signature symbols, implicit process bootstrap, and TLS in
Phase 7.
