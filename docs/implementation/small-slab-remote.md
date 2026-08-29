# Active-slab remote return and drain

Date: 2026-08-29

Status: implemented first Phase 4 checkpoint; bounded non-active discovery and
abandoned-owner reclamation are implemented separately; Phase 7 directly
consumes active-slab returns at cached-slot exhaustion

## Boundary and ownership

This checkpoint composes the existing atomic remote bitmap with immutable slab
descriptor routing, the selected active slab, and the explicit small runtime.
It adds no persistent metadata. Every slab already has two separately mapped,
64-byte-aligned records:

```text
local shadow   owner-only ordinary bitmap and summary   64 bytes
remote shadow  shared atomic returned bitmap            64 bytes
```

A same-owner return still modifies only the local shadow and, on a non-active
full-to-partial transition, the same thread's hint table. A cross-owner return
reads the immutable external descriptor, derives class/anchor/slot using
unsigned address arithmetic and the generated reciprocal, then performs one
release `fetch_or` on exactly one word of the isolated remote line. It does not
read or write the owner's local bitmap, active table, payload, registry record,
or any global policy state.

The owner drains only after an allocation attempt finds the selected local
bitmap empty. The cold path performs one acquire exchange per valid bitmap word
(one through four), merges returned bits into the owner-local bitmap, diagnoses
overlap, and immediately reuses a returned slot before considering hints or a
new slab. Normal allocation never reads shared remote state.

The Phase 7 cached-slot transition uses a narrower version of that established
contract. Once the active slab's cached IDs and local bitmap are both empty, it
derives the already-published active records directly, acquire-detaches at most
four remote words, merges them, and consumes one returned slot before entering
generic candidate/refill policy. The public cached hit remains unchanged. The
focused upper-small cycle measures 23.3 ns versus 93.9 ns through the generic
transition, with no metadata, TLS, payload access, or remote-writer change. The
bounded discovery and end-to-end result are recorded in
[remote-polling.md](remote-polling.md).

## Conservation and memory ordering

For every legally live slot, its availability is represented in exactly one
place across remote return and drain:

```text
allocated              local bit 0, remote bit 0
release-published       local bit 0, remote bit 1
acquire-drained         local bit 1, remote bit 0
reallocated             local bit 0, remote bit 0
```

The release RMW publishes the remote thread's prior object use. The owner's
acquire exchange observes that publication before making the slot locally
available. An OR before the exchange is returned by that exchange; an OR after
it remains set for the next drain. No sequentially consistent operation,
retrying CAS loop, lock, or wait is used.

This conservation rule also makes retirement safe without another per-slab
lifecycle word. Before publication, a legal remote free's local bit remains
allocated, so an empty check fails. After publication, either the remote bit is
pending or an owner drain has restored the local bit. An empty slab can retire
only after all local bits and zero remote bits prove that no legal remote return
still needs the record. Delayed duplicate frees remain invalid caller behavior;
the validating path diagnoses duplicates until a drain and diagnoses owner/local
overlap at the next drain.

Thread close makes one bounded pass over at most eight chunks. It acquire-drains
each described slab before its existing empty proof, including non-active
slabs, and quarantines overlap or corrupt routing. Thus a quiescent owner can
close after remote returns without a notification structure. A remote return
still racing before its release OR leaves its local bit allocated, so close
reports `NOT_EMPTY` and can be retried; it never waits.

## Runtime API and refill boundary

`nalloc_small_deallocate_routed` compares the descriptor's immutable
owner token with the registered freeing thread:

```text
same owner       -> existing local return and hint path
different owner  -> external remote bitmap release OR
```

The diagnostic validating API follows the same routing and validates exact object
starts and lock-free atomics. It detects a duplicate remote bit before owner
drain. The direct contract requires a valid live slab object and a canonical
registered freeing thread.

The first integrated benchmark exposed that `nalloc_small_allocate_slow`
revalidated the complete owner domain before every drain. That is appropriate
for an untrusted diagnostic boundary but cost about 1.03 us for a one-slot
remote-return/reuse cycle. The normal dispatcher now calls
`nalloc_small_allocate_transition` after its inline attempt fails. This
out-of-line path relies on the already-established registered-thread and small-
size contract, avoids whole-domain validation, and leaves the validating wrapper
available. The measured one-slot cycle fell to 116/121 ns with GCC/Clang.

## Deliberate limitation

Remote returns to the current active slab are discovered on exhaustion, and
thread close drains every described slab. Continued allocation now discovers
older returns through the one-RMW-preserving owner cursor in
[remote-polling.md](remote-polling.md); no owner-wide notification atomic was
added.

Abandoned-domain adoption preserves the external slab records and immutable
descriptor owner token. Its integrated reaper now drains and reclassifies slabs
without allocating from live domains; see
[abandoned-slab.md](abandoned-slab.md).

## Verification and measured cost

Focused tests cover validating cross-owner routing, duplicate detection before
drain, payload-byte preservation, retirement rejection while a remote bit is
pending, exact drain/reuse of a one-slot active slab, four-thread fan-in over all
256 slots, and final close draining a remotely returned non-active slab. The
pre-existing bitmap tests exhaustively cover one/two-bit state and concurrent
OR/exchange races. The complete 294-test development, ASan+UBSan, and TSan
suites pass, along with clang-format, dependency-aware clang-tidy, the
dependency-free Release build, and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| local allocate + original local return | 8.23–8.27 ns | 9.76–9.97 ns |
| local allocate + owner-routed return | 8.20–8.30 ns | 9.86–10.00 ns |
| descriptor-routed remote release OR | 3.96–3.97 ns | 3.97–3.99 ns |
| remote OR + normal drain/refill, then-one-slot class | 116 ns | 121 ns |

The routed-local comparison has no consistent regression above run variation.
The remote-only benchmark repeatedly ORs one already-set bit to isolate routing
plus contended RMW cost; it is a mechanism-cost benchmark, not a sequence of
legal frees. The then-one-slot cycle is a legal remote free, acquire drain, and
exact reuse through the normal direct transition boundary.

The core archive grows from 65,580/73,389 to 67,048/75,329 text bytes with
GCC/Clang, a 1,468/1,940-byte increase. `bitmap.c` remains 1,668/1,572 bytes;
the incremental code is routing, validation/drain composition, and the refill
boundary. At this checkpoint persistent metadata remained 64 remote bytes per
slab and 416 bytes per allocator thread; biased-reference/active-medium state
later reached 432 bytes, and the current variable-large composition is 456
bytes.

GCC and Clang AArch64 assembly for
`nalloc_small_deallocate_routed` performs descriptor arithmetic/load,
owner comparison, reciprocal slot reconstruction, and one release atomic RMW
on the remote branch. On this baseline AArch64 target both compilers emit their
outline `__aarch64_ldset8_rel` helper rather than assuming LSE; this is one
atomic operation, with no lock, retry in allocator code, VM call, global write,
or payload access. The local branch contains only ordinary owner-local stores.

Raw commands, variability, sizes, and assembly notes are in
[`benchmark-results/2026-08-25-remote-active-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-remote-active-slab-wsl2-aarch64.txt).

## Next boundary

The external drain and empty proof are now connected to abandoned-domain
reclamation in [abandoned-slab.md](abandoned-slab.md). Protected-page and
discard/residency evidence is recorded in
[cold-payload.md](cold-payload.md). Phase 5 medium allocation/free integration
is now recorded in [medium-runtime.md](medium-runtime.md).
