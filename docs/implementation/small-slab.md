# Guarded owner-local slab mechanism

Date: 2026-08-25

Status: implemented mechanism for all generated C40 classes, composed into the
explicit small runtime, and extended with Phase 4 remote routing/drain; public
API remains later work; dense-chunk huge-page preference is integrated

## Boundary and ownership

The Phase 3 mechanism connects generated size classes, owner-local page runs,
guarded slab shadows, payload commitment, immutable descriptors, and the local
bitmap primitive. The Phase 4 extension adds validating remote routing and owner
drain while leaving small-slabs selection to the layer above.

The current C40 table is generated for 4-KiB native payload pages. Slab
creation rejects other native page geometries instead of silently multiplying
those shapes by 16 on a 64-KiB system. A later generator/profile variant must
choose and measure native-page-specific shapes before enabling those platforms;
the guarded record mapper itself already supports them.

Each live slab has two separately mapped records indexed by its 32-bit anchor
page ID:

```text
local_base + anchor * 64   owner-only ordinary bitmap cache line
remote_base + anchor * 64  explicitly shared atomic bitmap cache line
```

The owner alone initializes and modifies the local record. This phase also
initializes the remote record while the descriptor is absent, then only reads
it under exclusive retirement to prove that no remote return is pending.
Phase 4 now exposes concurrent remote return and owner drain without adding a
per-slab lifecycle word; the bitmap conservation proof is recorded in
[small-slab-remote.md](small-slab-remote.md). Live-slab migration is still
prohibited.

The fast owner-local allocation/return helpers write only the selected local
cache line. They contain no atomic operation, lock, global mutation, VM call,
tree, hash lookup, or payload access. The local control line is separate from
the remote line, descriptors, page bitmap, and future TLS small-slabs state.
Creating the final slab that fills a committed chunk invokes the cold
best-effort huge-page policy only after descriptor publication; this does not
enter allocation from an existing slab. See [huge-page.md](huge-page.md).

## Sparse slab-record mapping

The 256-GiB local and 256-GiB remote G16/4-KiB shadows cannot use an eagerly
resident direct commit root. Both use the reusable three-level metadata
transaction introduced for run records:

```text
commit root (140 KiB eager at G16/4 KiB)
  -> ordinary commit-state page (lazy)
       -> slab commit-state page (lazy)
            -> local or remote record page (lazy)
```

One slab commit-state record governs one native page containing 64 control
records at 4 KiB. Local target-page records come first; remote target-page
records follow them. Validating mapping is arithmetic:

```text
record = plane_base + anchor * 64
target_unit = (record - plane_base) / native_page_size
state_unit = target_unit                         // local
state_unit = local_target_pages + target_unit    // remote
state_record = slab_state_base + state_unit * 8
root_record = commit_state_base +
              (primary_target_pages + run_state_pages +
               state_page_index) * 8
top_record = commit_root_base + root_page_index * 8
```

At G16/4 KiB, the two direct shadows have 134,217,728 native target pages.
Their state plane reserves 1 GiB. Its 262,144 pages add 2 MiB to the ordinary
commit-state plane and increase the eager root from 136 KiB to 140 KiB. A
completely fresh local-plus-remote path commits at most six 4-KiB metadata
pages. Nearby anchors share target pages and upper hierarchy pages.

Virtual reservation is intentionally pessimistic; commitment is sparse. One
dense group of up to 64 slab anchors needs one 4-KiB local target page and one
4-KiB remote target page, although the records themselves contain only 128
bytes per live slab. No state or pointer resides in payload.

## Creation and retirement transaction

`nalloc_small_slab_create` is cold and out of line. One invocation owns this order:

1. validate the generated class and owner-local arena;
2. reserve the class's one-to-128-page shape within one owned chunk;
3. construct the immutable owner/class/shape/chunk-local-anchor descriptor;
4. prepare the local and remote guarded record pages;
5. initialize the local bitmap with every valid slot free and the remote
   bitmap empty;
6. prepare the descriptor page and capture fresh/retained payload state;
7. skip payload commit for retained pages, otherwise commit without reading or
   writing payload bytes;
8. publish the complete descriptor span last;
9. return the anchor only after publication succeeds.

A known-safe skipped/retryable metadata failure before payload VM work returns
logical pages to the same owner. An uncertain metadata or payload commit keeps
the logical reservation; an accessible descriptor span is marked
`QUARANTINED`. Already committed private metadata and payload pages otherwise
remain retained for reuse. Logical free and physical reclamation are separate.
Output remains unchanged unless the operation succeeds.

Empty retirement checks the exact owner, class, shape, anchor, local bitmap,
and zero remote pending state. It replaces the complete descriptor span with
external `RETAINED` state before returning logical pages to the arena. Payload
remains committed under the current retention policy. The reusable transition
is recorded in [payload-state.md](payload-state.md).

## Local operations

Allocation uses the external local bitmap summary, two `ctz` operations, one
bit clear, and arithmetic payload reconstruction:

```text
local = local_base + anchor * 64
word = ctz(local.nonempty_word_mask)
slot = word * 64 + ctz(local.free_words[word])
clear slot and empty summary bit if needed
address = user_base + anchor * page_size + slot * class_size
```

Unvalidating same-owner return assumes a published descriptor has already
established the class, anchor, owner, exact object start, and slab bound. It
uses the generated Q32 reciprocal to reconstruct the slot and sets an ordinary
local bit. Address ordering and subtraction use unsigned `uintptr_t`; signed
`intptr_t` would add undefined signed-overflow risk.

The reusable 24-byte `nalloc_small_slab_return_lane` is a richer owner-epoch
representation for `slab[class]`:

```text
payload base          uintptr_t
local bitmap address  external-metadata pointer
Q32 reciprocal        32 bits
slab pages             16 bits
slot shift/mode         8 bits
reserved                8 bits
```

Preparation resolves the payload base and external local-bitmap address once.
Consumption first performs one unsigned half-open slab-range comparison. A
power-of-two class uses `offset >> slot_shift`; every other class uses
`high32(offset * reciprocal)`. The generated reciprocal is exact without a
correction under the generated slab bound: non-power-of-two classes remain
within 128 KiB, while the 512-KiB class is an exact power of two. A hit sets only the owner-local bit and
does not reload a descriptor, class, anchor, owner token, or policy state. A
range miss changes nothing and transfers to general routing. The lane must be
invalidated or replaced before its slab can retire, transfer ownership, or be
republished with a different generation. The current preload lifetime does not
retire registered live-owner slabs, so range replacement is its only normal
lane transition.

The lane is deliberately one entry rather than an object cache or a linear
array of recent slabs. Older slab pointers consume their already-published
immutable eight-byte page descriptor as a second bound route. This keeps
the one-lane miss O(1), avoids a TLS search, and preserves the separately
mapped metadata invariant.

Cold validating helpers validate the descriptor and external record publication.
Validating free first proves the descriptor metadata page committed, so a foreign
payload-region pointer cannot fault by selecting inaccessible metadata. It
then reconstructs the chunk-local anchor, rejects interior pointers, and uses
validating bitmap return to diagnose a duplicate local free. These checks are a
boundary/debug path, not the intended normal allocation path.

## Mechanism versus policy

This package fixes only these mechanisms:

- arithmetic local/remote record routing;
- sparse guarded metadata preparation and resolution;
- class-shaped slab creation and immutable descriptor publication;
- owner-local bitmap allocation/return;
- one-entry bound owner-local return lane;
- remote bitmap return/drain;
- exact empty retirement.

The compact `nalloc_small_slabs` record, derived density categories, complete
owner-only circular reuse queues, density reorder, and direct cold unlink
are implemented above this mechanism in
[small-slabs.md](small-slabs.md). Older-full-slab discovery and abandonment
remain Phase 4 policy. Keeping policy out of slab mechanics allows density
experiments without changing mapping, publication, or bitmap correctness.

## Verification and measured cost

Focused platform tests fill, exhaust, reverse-free, and retire every generated
class. They verify exact addresses and alignment, unchanged output on failure,
nonempty retirement rejection, duplicate/interior/wrong-owner/wrong-class
rejection, safe rejection through an uncommitted descriptor page, validating
remote owner/corruption/duplicate rejection, external-only return/drain,
payload-byte preservation across free, payload-commit failure rollback, and
successful reuse. Geometry tests freeze G16/4-KiB and G1/64-KiB state sizes plus
first/last local and remote mappings. The reusable deep-transaction tests cover
failure at each VM level and skip-without-polling behavior.

The complete 294-test development, ASan+UBSan, and TSan suites pass, along with
dependency-aware clang-tidy, clang-format, the dependency-free Release build,
and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Allocate + immediate same-owner return | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| class 0 | 5.97 ns | 7.22 ns |
| class 3 (64 bytes) | 5.85 ns | 7.21 ns |
| class 15 | 5.83 ns | 7.21 ns |
| class 39 | 5.82 ns | 7.26 ns |
| cold validating class 3 | 67.1 ns | 66.2 ns |

The benchmark keeps class and anchor as runtime fixture state, so these are
generic slab-mechanism results, not the later TLS small-slabs or compile-time
C++ path. The GCC coefficient of variation is at most 1.04% on the direct
cases and Clang at most 0.46%.

The slab and slab-plane objects total 3,004/3,156 text bytes with GCC/Clang.
Geometry growth and reusable deep-plane extraction bring the complete core
archive from the previous 54,452/60,995-byte checkpoint to 58,364/65,033 text
bytes, a 3,912/4,038-byte increase. AArch64 inspection of the inlined generic
loop shows ordinary loads/stores, bit scans, multiply/shift, and address
arithmetic; it contains no atomic instruction, call to a VM primitive, lock,
retry loop, or payload dereference.

Raw environment, commands, variability, footprint, and assembly notes are in
[`benchmark-results/2026-08-25-slab-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-slab-wsl2-aarch64.txt).

## Next boundary

The small-slabs package supplies compact C40 `slab[class]` and `reuse_tail`
arrays, slab reuse, complete circular reuse queues, density reorder,
direct cold unlink, randomized single-thread coverage, assembly inspection,
and `.text` comparison. The
[small-runtime integration](small-runtime.md) composes it with the production
owner domain and bounded node-backed refill. The first Phase 4 remote-return
checkpoint is implemented in [small-slab-remote.md](small-slab-remote.md).
Bounded older-full-slab discovery is implemented in
[remote-polling.md](remote-polling.md). Abandoned-owner reclamation remains;
normal-signature allocation remains Phase 7.
