# Small allocation runtime

Date: 2026-09-01

Status: production C40 fixed-slot path backed by shared 16-MiB page containers

## Boundary and state

`nalloc_small_runtime` composes immutable geometry, owner registration,
maintenance, density policy, VM operations, and the variable-page runtime used
as the production slab page provider. It owns no process singleton or TLS;
`preload.c` supplies those process-facing choices.

Each registered thread exclusively owns 448 bytes:

```text
biased slab references           164 bytes  C40 plus non-small sentinel
circular reuse-queue tails       160 bytes
shared-slab presence word          4 bytes
C40 density-reorder mask           8 bytes
variable page cursor/FIFO          24 bytes
owner domain                       80 bytes
claim/lifecycle fields              8 bytes
total                             448 bytes
```

The first slab-reference array remains at offset zero. Zero-filled biased
references mean exhausted, including before thread registration. Different
threads' records must not share a mutable cache line; the structure does not
apply universal padding.

The owner domain still contains the reusable ordinary page-arena record because
registration, maintenance, and reference mechanisms share that type. The
production allocation path keeps its chunk count zero and does not acquire
ordinary small chunks. Every production slab range comes from the shared
16-MiB provider documented in
[large-runtime.md](large-runtime.md) and
[shared-page-containers.md](shared-page-containers.md).

All slab descriptors, owner-local bitmaps, isolated remote bitmaps, queue links,
and page state are external shadow metadata. Payload decommit cannot remove
allocator bookkeeping. Freed objects are never used as links or scratch.

## Prepare, consume, transition

Initialization and registration validate geometry, ownership, policies, and
zero-default state once. The normal allocation attempt is:

```text
size -> generated class or permanent non-small sentinel
slab[class] -> biased 32-bit page reference
external owner-local bitmap by arithmetic
pop one cached byte slot or advance one contiguous sequence
user_base + page_id * page_size + slot * class_size
```

There is no lifecycle branch before this attempt. An unregistered thread sees
the same exhausted zero reference as a registered thread whose class needs a
refill. Registration and structural validation belong to the out-of-line
transition.

The local hit performs no lock, atomic, global mutation, OS call, descriptor
lookup, or payload access. A same-owner free that routes to the bound slab uses
reciprocal slot arithmetic and modifies only that slab's owner-local bitmap.
A general same-owner free derives and validates the external descriptor before
the same local return. A remote free performs one release OR in the isolated
remote bitmap and never reads or writes payload.

When local consumable state is exhausted, one bitmap transition either
publishes another contiguous sequence, fills the compact slot-ID cache, or
reports true slab exhaustion. It does not preview and then repeat the same
availability check.

The noinline refill then:

1. scans the complete owner-local queue according to density policy;
2. opportunistically drains isolated remote-return words;
3. chooses a dense or empty reusable slab when available;
4. reserves at most 128 pages from the current shared container otherwise;
5. prepares the existing external slab bitmap and descriptor span;
6. publishes the slab only after all fallible prerequisites succeed; and
7. installs it as the class slab and consumes the triggering allocation.

The shared page reservation is contained within one 2-MiB geometry chunk and
prefers low page IDs. Keeping the selected container current across consecutive
slab refills avoids one container transition per slab. The page provider is
not consulted again until the next actual slab refill.

## Slab lifecycle

A fixed slab contains only equal-size user objects. Its shape comes from the
generated 40-class table:

- class ceiling: 32,768 bytes;
- normal class shape ceiling: 128 KiB or 32 pages;
- exact 32-KiB class shape: 512 KiB, 128 pages, and 16 slots;
- maximum slots: 256;
- class record: 16 read-only bytes;
- local and remote allocation state: external bitmap planes.

The class queue contains every owned slab except the selected one. Compact
page IDs and external links avoid payload nodes. Density policy prefers dense
partial slabs, permits empty reuse, and can leave sparse slabs without new
allocations so they drain naturally.

An empty slab retires its complete descriptor span before returning its exact
page range to the shared container. A remote return racing with owner drain is
either detached by that acquire exchange or remains set for the next drain.
The owner cannot retire a slab until local availability is complete and the
remote bitmap is empty.

Before a variable-page transition, one owner-only pass drains and retires empty
small slabs. Before a small transition from variable allocations, the shared
container policy may preserve one reuse floor and retire excess proved-empty
containers. These are allocation transitions, never `free()` work.

## Thread close and abandonment

Close first proves that every selected/queued slab and variable range is empty.
It drains remote state, retires empty slabs, reconciles the complete variable
container FIFO, and only then publishes the owner slot inactive. A live object
returns `NOT_EMPTY` without losing ownership.

Abandonment publishes external owner state so a reaper can adopt it without
consulting the dead thread's TLS. The reaper uses the existing owner registry,
slab descriptors, and variable-container head markers. Remote writers continue
to target only stable external remote lines. Ownership transfer never waits for
the abandoned thread.

## Memory ordering

Local allocation and local free use ordinary operations because one owner
writes the local slab line. Remote free publishes one bit with release ordering.
Owner drain uses acquire exchange; no stronger ordering is required. Slab
descriptor publication occurs after bitmap initialization. Descriptor
retirement occurs before exact page return. The container cannot retire until
all child descriptors and remote-return sources are gone.

## Policy and mechanism

Mechanisms:

- generated size mapping and reciprocal slot arithmetic;
- owner-local and isolated remote bitmaps;
- complete compact-ID reuse queue;
- exact shared page reservation/return;
- descriptor publication and retirement;
- owner registration, abandonment, and reaping.

Policies:

- class table and slab shapes;
- density thresholds and sparse fallback;
- remote polling window;
- slab page placement direction;
- empty-container retention and physical discard;
- maintenance scheduling.

The ordinary page arena remains a reusable/reference mechanism, not a hidden
production fallback. Policy experiments must not reintroduce source-specific
small allocation branches into the public allocator.

## Footprint and evidence

The shared-provider connection adds no TLS, owner-state, or persistent metadata
bytes. Production TLS remains 472 bytes and the registered owner state remains
448 bytes. The slab range uses metadata records that already exist for its page
IDs. The payload contains zero allocator bytes.

Focused GoogleTests cover every class, empty/full/boundary states, complete
queue behavior, density selection, local and remote return, protected payload,
shared range return, abandonment, and production-ceiling randomized models.
Google Benchmarks cover hot local allocation/free, exhaustion, refill, remote
drain, and shared page reservation. Final compiler assembly and allocator-wide
comparison results are recorded separately under `benchmark-results/`.
