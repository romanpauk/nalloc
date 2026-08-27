# Abandoned ownership-domain set

Status: implemented standalone mechanism, 2026-08-24

This slice makes an abandoned owner registry entry discoverable without a
global lock or intrusive linked queue. It begins exactly one registry adoption.
The compact manifest is now recorded in
[owned-chunk-manifest.md](owned-chunk-manifest.md), but complete arena recovery
and returned slab/run draining are not yet integrated.

## Why a level-triggered bitmap

The earlier roadmap expected an MPSC stack using a compact link in every owner
record. That design creates a difficult recovery interval: if a publisher is
paused after modifying its link but before publishing the head, a scanner must
either wait, risk duplicate insertion/cycles, or prevent record reuse until the
old entry is detached. A stable owner slot already supplies a bounded integer
domain, so a bitmap expresses the required condition directly:

```text
bit[slot] == 1   owner slot may be ABANDONED
registry state  authoritative truth
```

Setting a bit twice is harmless. A stale bit after adoption or slot-generation
reuse is harmless because selection validates the registry's current token and
state before mutation. There is no next pointer, tag, queue ABA, or link
lifetime. This follows the architecture rule to prefer bitmaps when they can
replace linked structures.

## Representation and ownership

```text
64 atomic uint64_t groups x 64 slots = 4096 bits = 512 bytes/node
production registry ceiling                     = 4095 slots
unused final bit                                 = permanently zero
```

The set is exactly 512 bytes and 64-byte aligned. Eight dense words share each
cache line. Publication and adoption are cold lifecycle work, not local
allocation or free, so universal one-word cache-line padding would increase a
node set to 4 KiB without protecting a hot single-writer path. The complete set
costs about 0.125 bytes per supported owner slot.

The initial mechanism deliberately has no global summary word. At the fixed
ceiling, a complete hint scan is only 64 atomic word loads; adding a summary
would add another shared RMW and contention point to every empty-to-nonempty
group transition. A summary remains a policy-neutral future optimization only
if reaper measurements justify it.

## Publication and selection

After release-publishing its registry state as `ABANDONED`, an exiting owner
validates its exact token and release-`fetch_or`s its slot bit. Publication is
idempotent and wait-free when the required 64-bit atomic is lock-free. A race
that changes the registry after validation can leave only a stale level bit.

Selection accepts a start group and a group budget:

1. For each selected group in circular order, acquire-load one word.
2. For each captured bit, acquire-`fetch_and` it away and validate the current
   registry record.
3. Attempt the exact `ABANDONED -> ADOPTING` CAS. If interference leaves the
   record abandoned, release-restore its signal for a later caller.
4. If no signaled candidate wins, scan the same bounded registry groups
   directly and attempt each authoritative `ABANDONED` record.

The direct pass is required for progress, not ordinary performance. It finds a
publisher paused after registry abandonment but before its bitmap signal. It
also recovers if an adopter is paused after clearing a bit but before its state
CAS. A successful direct adoption clears any stale bit best-effort.

For budget `B`, the mechanism loads at most `B` bitmap words and validates each
of the same `64 * B` registry slots at most twice. At the production ceiling a
complete call performs two linear passes over one 4,095-record dimension; it is
not a nested search over independently growing collections. Policy normally
uses a small budget and advances its own group cursor.

The range-aware entry points map a contiguous global registry range onto local
record and signal indices. Tokens retain their global 12-bit slot; checked
subtraction occurs only after proving the token lies within
`[first_slot, first_slot + record_count)`. This permits disjoint future node
ranges while preserving the same 512-byte set. The original APIs remain
zero-based wrappers. Slot selection is recorded in
[registry-slot-pool.md](registry-slot-pool.md).

## Progress and failure boundaries

- No operation waits for a particular owner, publisher, or adopter.
- A publisher paused before or after its bitmap RMW cannot hide other domains.
- A paused caller before the adoption CAS owns no state; another caller can win
  through the direct scan.
- A caller paused after `ABANDONED -> ADOPTING` can strand only that one domain;
  other slots and nodes remain selectable.
- Stale and corrupt signals are cleared or ignored. Corrupt registry state is
  never adopted.
- Output remains unchanged on an empty bounded search or invalid request.

Every operation is allocation-free and performs no mutex, spinlock,
sequentially consistent operation, VM call, tree/hash lookup, stored-address
access, or payload access. Local allocation/free, small remote free, and medium
remote-run publication do not access this plane.

## Memory order

- Registry `ABANDONED` release publication precedes the bitmap's release OR.
- Candidate removal uses acquire RMW before reading the external registry.
  The registry snapshot and adoption CAS independently use acquire and
  acquire-release ordering, so correctness does not depend on the hint.
- Signal restoration uses release OR.
- Clearing a bit after a successful direct registry adoption is relaxed: the
  registry CAS, not clearing advisory state, publishes adoption.

## Verification and measured cost

Twelve focused GoogleTests cover exact maximum layout and runtime lock freedom;
idempotent publication; signaled adoption; missing and cleared signal recovery;
bounded and circular group search; the final partial group; stale bits across
owner-generation reuse; a nonzero global slot range; sixteen-way adopter and
duplicate-publisher races; and invalid/corrupt state. The complete 248-test
development, ASan+UBSan, and TSan
suites pass, along with dependency-aware clang-tidy, clang-format, the
dependency-free Release build, and MinGW Windows x64 cross-compilation.

Seven-repetition optimized WSL2 AArch64 median CPU times are:

| Operation | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| abandon + signal + adopt + publish active | 25.7 ns | 28.3 ns |
| missing signal, abandoned slot last in group | 214 ns | 173 ns |
| empty authoritative 64-record group scan | 207 ns | 166 ns |
| idempotent signal, 1 thread | 4.10 ns | 4.61 ns |
| idempotent signal, 2 threads | 25.4 ns | 27.5 ns |
| idempotent signal, 4 threads | 59.1 ns | 57.0 ns |
| idempotent signal, 8 threads | 115 ns | 119 ns |

The duplicate-publisher benchmark deliberately makes every thread perform an
RMW on one already-set slot. It is a contention ceiling, not a normal teardown
pattern. The missing-signal result quantifies the recovery guarantee and is why
policy should use the bitmap signal first and invoke scanning only in bounded
reaper work.

The production object has 1,256/1,220 bytes of executable sections with
GCC/Clang. The complete archive is 41,984/46,248 text bytes, a 1,468/1,504-byte
increase over the owner-registry checkpoint including unwind-table accounting.
AArch64 inspection shows signal publication as one release atomic OR after cold
token/state validation. Selection contains bounded loops, `ctz`, acquire
bit-clear RMWs, and calls to the shared registry adoption transition; there is
no unbounded polling loop.

Raw commands, coefficients of variation, sizes, and assembly notes are in
[`benchmark-results/2026-08-24-abandoned-set-wsl2-aarch64.txt`](../../benchmark-results/2026-08-24-abandoned-set-wsl2-aarch64.txt).

## Next boundary

The stable-domain transaction in [owner-recovery.md](owner-recovery.md) now
combines manifest publication, registry abandonment, set signaling, acquire
restoration, exact external-state validation, rollback signaling, and registry
reactivation. Allocation-unit remote return reconciliation now occurs in the
exclusive reaper through slab and unit-slab bitmaps after adoption.
