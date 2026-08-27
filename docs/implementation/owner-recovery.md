# Stable-domain owner recovery

Status: production manifest restoration and lifecycle transfer; legacy
returned-run reconciliation removed, 2026-08-26

## Boundary

Owner recovery joins the registry, immutable owned-chunk manifest, abandoned
set, guarded metadata readiness checks, and owner-local page arena. It revives
one quiescent domain under the same compact token. It never accesses payload
memory and does not drain allocation-return metadata itself.

Small and medium return state remains in each allocation unit's external remote
bitmap. After recovery publishes the restored domain `ACTIVE`, the exclusive
reaper drains and validates those bitmaps through the slab and unit-slab
mechanisms. This separation avoids rebuilding a second return queue inside the
registry.

Production ceilings are 4,095 registry records, 4,096 abandoned bits in 64
groups, eight chunks per owner arena, and 512 dense descriptors per described
chunk. The caller bounds discovery groups; complete external validation is cold
thread-lifecycle work.

## Abandon transaction

The already-quiescent owner:

1. validates its exact arena and stable token;
2. prepares the guarded manifest page;
3. writes all eight manifest words, including the zero tail;
4. release-publishes registry `ABANDONED`;
5. release-ORs the advisory abandoned-set bit.

All fallible VM work precedes registry publication. A skipped, failed, or
quarantined metadata preparation reports `METADATA_UNAVAILABLE` and leaves the
domain `ACTIVE`. If advisory signaling fails after abandonment, bounded direct
registry scanning still finds the domain and the API reports `UNSIGNALED`.

## Adopt transaction

One winner acquire-release claims `ABANDONED -> ADOPTING`, then:

1. resolves the immutable manifest arithmetically;
2. restores a private candidate arena;
3. proves every referenced lifecycle, chunk, and descriptor page committed;
4. validates lifecycle stamps, page bitmaps, isolation masks, and descriptors;
5. release-publishes registry `ACTIVE` under the unchanged token;
6. publishes the candidate arena and token to caller outputs.

Outputs remain unchanged until the complete candidate is accepted. A malformed
or inaccessible candidate is restored to `ABANDONED` and its advisory bit is
republished. Each final transition is one exact CAS. Interference reports
`STRANDED`; recovery never retries into a possibly later adoption epoch and
never waits for a paused owner.

The subsequent reaper owns unit-slab remote drain, empty retirement,
reabandonment of live allocations, and final close. Isolation bits in the
manifest ensure prepared medium chunks cannot enter ordinary page selection
during transfer.

## Memory order and evidence

```text
manifest writes
  -> release ABANDONED
  -> acquire-release ADOPTING
  -> ordinary candidate reads
  -> release ACTIVE
```

Root-first acquire readiness checks authorize access to guarded child metadata.
The abandoned set is advisory and uses release RMW publication. No sequentially
consistent operation, lock, allocator call, payload access, or hidden VM work
is introduced.

Focused tests cover described and undescribed arenas, the eight-chunk ceiling,
missing advisory signaling, corrupt manifests, uncommitted forged metadata,
generation mismatch rollback, invalid inputs, and unchanged outputs. Current
reaper/unit-slab tests, rather than recovery tests, cover remote-return drain
races. Historical exact-run recovery measurements remain archived but are not
built as current benchmarks.
