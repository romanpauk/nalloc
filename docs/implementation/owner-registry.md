# Owner registry

Status: production lifecycle mechanism; legacy returned-run queue and publisher
lease field removed, 2026-08-26

## Boundary and representation

The owner registry gives each stable allocator domain one compact generation-
tagged identity and one cache-line-isolated shared lifecycle record. It does not
route small or medium remote frees; those go directly to isolated external
remote bitmaps.

One record is 64 bytes:

```text
bytes  0..7   atomic lifecycle/generation/slot word
bytes  8..63  zero padding for cache-line isolation

control word
[ 2: 0] state
[22: 3] nonwrapping generation
[34:23] registry slot
[63:35] zero
```

The 32-bit token remains `generation << 12 | slot`. Generation zero and the
all-ones token are invalid. There are at most 4,095 slots and 1,048,575
generations per slot. The complete guarded plane is 262,080 bytes. Padding is a
deliberate ownership cost: unrelated domain lifecycle writers never share a
line.

The retired exact-run design also stored a versioned MPSC head and a 20-bit
publisher count in this record. No production path used those fields after
medium return moved to the unit-slab remote bitmap, so the fields, APIs, tests,
and benchmarks were deleted rather than retained as reference machinery.

## Lifecycle and progress

```text
UNINITIALIZED -> INITIALIZING -> ACTIVE -> CLOSING -> AVAILABLE
                                   |
                                   |   -> QUARANTINED
                                   v
                               ABANDONED -> ADOPTING -> ACTIVE

generation exhaustion -> QUARANTINED
```

Activation claims `UNINITIALIZED` or `AVAILABLE`, publishes the next generation
through `INITIALIZING`, and then publishes `ACTIVE`. Abandonment and adoption
preserve the token so immutable slab and unit-slab heads need no rewrite.
Rejection restores `ABANDONED`; unrecoverable active-domain corruption moves to
`QUARANTINED`. Final close is allowed only after the caller has reconciled all
external returns and retired every chunk.

Each edge is one strong compare-exchange against the exact control word. A
failed CAS returns immediately; no thread owns a transition that another thread
must poll, and there is no lock, spinlock, queue traversal, OS call, allocation,
or payload access. Generation exhaustion never wraps.

## Memory order

- Activation and adoption use acquire-release when claiming prior shared state.
- Manifest writes precede release publication of `ABANDONED`; the adopter's
  acquire-release CAS authorizes ordinary manifest reads.
- Publication of `ACTIVE`, restoration of `ABANDONED`, quarantine, and
  `AVAILABLE` use release ordering.
- Snapshot and validation loads use acquire ordering.
- Slot availability is release-published only after registry `AVAILABLE`, so a
  later acquire slot claim observes the completed prior lifetime.

No sequentially consistent operation is used. Small/medium allocation and
deallocation do not access this cache line.

## Evidence

Compile-time assertions freeze the 64-byte size and alignment. Focused tests
cover token bounds, activation/abandon/adoption/close/reuse, generation
exhaustion, exact quarantine, malformed encodings, null inputs, and unchanged
outputs. `production_owner_registry_benchmark.cpp` measures only the current
abandon/adopt lifecycle; the retired queue and lease benchmarks are not built.

Historical queue measurements remain in
[`benchmark-results/2026-08-24-owner-registry-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-owner-registry-wsl2-aarch64.txt)
and must not be interpreted as current production cost.
