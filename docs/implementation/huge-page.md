# Phase 6 dense-chunk huge-page preference

Date: 2026-08-25

Status: production mechanism, strict ordinary-chunk eligibility, and
exhaustion-conditioned variable-container policy implemented; immediate and
delayed sparse-hole lifecycles measured

## Decision

Nalloc opportunistically asks the OS to back a fully committed payload chunk
with transparent huge pages. It does not make huge pages a correctness or
availability requirement. On the 4-KiB G1/G16 profiles, one 512-page allocator
chunk is exactly 2 MiB, matching the huge-page size reported by the measured
Linux platform. Other page sizes and kernels use the queried sizes rather than
assuming this equality.

The ordinary-chunk policy has two deliberately strict eligibility points:

```text
owner publishes the final slab or medium run in a chunk
  -> ordinary page bitmap has no free page
  -> all 512 external descriptors are canonical, live, and COMMITTED
  -> select only complete huge pages inside the payload chunk
  -> issue best-effort PREFER advice
  -> record success once for this chunk ownership lifecycle

small demand exhausts the first owner chunk and claims a later chunk
  -> all 512 ordinary page bits are still free
  -> commit the complete payload range without touching it
  -> publish all 512 external descriptors RETAINED
  -> issue best-effort PREFER advice before the first slab publication
  -> record success once for this chunk ownership lifecycle
```

Both capture high-confidence cases where collapse can reduce TLB pressure
without promoting holes or inaccessible pages. The second case has logical
holes but no inaccessible virtual-page holes: every page is accessible and
externally `RETAINED` before advice. A partially assigned chunk, a final
partial geometry chunk, a mixed live/free chunk, or a descriptor in transition
is not eligible. The initial owner small chunk remains sparse. Variable
containers separately advise every complete
huge-aligned subrange after commitment when their caller's cold policy requests
it. Large-route containers request advice immediately. Medium-route containers
use one 2-MiB geometry. The first receives best-effort `AVOID` advice so a
sparse batch-1 container has an explicit base-page VMA; later medium containers
receive `PREFER` advice. This keeps protection changes from merging the sparse
VMA into dense ranges.

Metadata, guard, control, and shadow regions are never promoted by this hook.
They are intentionally sparse and independently protected; huge backing there
could increase physical working set and couple unrelated metadata pages. The
advised range is payload only. Neither eligibility checking nor the VM backend
reads or writes payload contents.

## Mechanism and platform contract

The VM capability contract now separates huge-page size discovery from
advice. `NALLOC_VM_CAP_HUGE_PAGE_QUERY` means a canonical power-of-two size is
available. `NALLOC_VM_CAP_HUGE_PAGE_ADVISE` means `PREFER` and `AVOID` may be
dispatched for valid ranges. Advice must preserve access permissions and
contents; unsupported advice is a normal result.

Linux implements the modes with `MADV_HUGEPAGE` and `MADV_NOHUGEPAGE`. This
sets VMA policy and permits collapse; success does not prove that physical huge
backing exists immediately. The kernel may collapse later, split under
reclamation, and collapse again. Windows still reports
`GetLargePageMinimum`, but the portable backend does not claim an advice
capability: explicit large-page allocation requires privilege, eager physical
commit, different release/fallback handling, and should be evaluated with the
large-allocation lifecycle rather than hidden under this hook. Other supported
POSIX platforms currently return `UNSUPPORTED`.

`nalloc_vm_try_huge_page_range` uses checked unsigned `uintptr_t`
arithmetic to select the maximal huge-aligned interior of a half-open payload
range. It rejects overflow and ranges containing no complete huge page. Thus a
platform whose allocator chunks contain several huge pages can advise them all,
while a chunk smaller than the platform huge page is skipped safely.

## Ownership, cost, and failure

The geometry layout caches the queried huge-page size and VM capabilities.
This adds 16 bytes, including alignment, to the process/node geometry handle.
The 128-byte owner-local chunk bitmap reuses one padding byte for
`huge_page_advised`; there is no per-chunk metadata growth and no new geometry
region. Only the chunk owner writes this byte. It is reset when a new ownership
lifecycle initializes the bitmap.

The common small-allocation bitmap path, variable-slot consume path, and all
local/remote free paths are unchanged: zero new atomics, locks, VM calls, or
payload accesses. Slab creation calls the cold policy hook only after descriptor
publication. A second-or-later small chunk may instead receive advice after its
complete retained/free state is published and before slab creation. The caller
selects that exhaustion-only policy; the page-arena mechanism does not apply it
to the first chunk. Variable-container preparation receives one compact caller-owned
backing policy (`DEFAULT`, `PREFER_HUGE`, or `AVOID_HUGE`) and records successful
preference in the existing large-head flags. Avoid advice is best-effort and
needs no persistent fact. The ordinary not-full rejection is an O(1)
owner-local summary check. At the first full candidate, eligibility performs
one bounded scan of 512 dense eight-byte descriptors, then at most one OS
advice call. A successful
advice is not repeated during that ownership lifecycle. A failed advice leaves
the flag clear and may be retried after a later fill event; it never rolls back
or fails the allocation that made the chunk eligible.

The descriptor publication is the truth used by the scan. Consequently the
advice cannot precede payload commitment, cannot promote an unpublished run,
and cannot observe freed user objects for allocator bookkeeping. There is no
new shared atomic protocol or memory order: all policy state is owner-local and
descriptor publication has already completed.

## Verification and measurements

GoogleTests cover checked interior arithmetic near unsigned boundaries,
backend validation and injected failure, real Linux prefer/avoid calls, a
fully committed descriptor chunk, protected payload proving metadata-only
eligibility, once-only success, retry after failure, cold variable backing
selection, and failed best-effort advice. The current complete development and
ASan/UBSan suites pass 521/521 and 520/520 tests; a 12-test focused TSan set
covers the handoff and existing remote-return/drain race. Dependency-aware
clang-tidy, clang-format, dependency-free Release, and MinGW Windows x64
cross-compilation also pass. Current commands and footprint are in
[`2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-variable-small-handoff-acceptance-wsl2-aarch64.txt).

Seven-repetition optimized WSL2 AArch64 medians are:

| Cold mechanism | GCC 16.2 | Clang 22.1 |
|---|---:|---:|
| huge-aligned interior arithmetic | 1.98 ns | 1.24 ns |
| scan 512 committed descriptors | 674 ns | 780 ns |
| repeated Linux `MADV_HUGEPAGE` dispatch | 115 ns | 122 ns |

The scan and advice are one-time dense-chunk slow-path costs, not allocation
latencies. Repeating advice benchmarks syscall/dispatch cost only; it does not
measure collapse time or prove physical backing. The earlier
[discard experiment](../experiments/discard.md) separately observed 32 MiB of
anonymous huge backing after explicit advice on this host.

The complete core archive grows from 79,444 to 80,496 text bytes with GCC and
from 89,911 to 91,111 with Clang. The owner policy function is 364/388 bytes,
the descriptor scan is 144/180 bytes, and the checked range helper is 104/112
bytes. GCC and Clang assembly inspection confirms the existing small local
allocate/free functions contain no branch or reference to huge-page advice.
Raw commands and results are in
[`benchmark-results/2026-08-25-huge-page-wsl2-aarch64.txt`](../../benchmark-results/2026-08-25-huge-page-wsl2-aarch64.txt).

The 2026-08-31 dense-small policy uses the free/retained eligibility point to
remove per-slab protection changes from the first-touch phase. In five Release
processes the one-way 16-MiB small phase falls from 4,241 to 664 timed minor
faults and from 5,909.604 to 2,381.951 ns/pair, while cleanup RSS remains about
21.3 MiB. The measured host did not reduce this to one fault per 2-MiB chunk;
successful advice remains a VMA policy request rather than proof of immediate
THP backing. The first 32-KiB batch-one case remains unadvised and records zero
timed faults. Raw results are in
[`2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt`](../../benchmark-results/2026-08-31-small-dense-chunk-final-comparison-wsl2-aarch64.txt).

## Sparse-hole workload

The real allocator workload in
[retention-workloads.md](../experiments/retention-workloads.md) filled one
2-MiB chunk with eight medium runs, retained one 256-KiB survivor, and reclaimed
the other 448 pages through the explicit owner hook. On the measured host this
reduced RSS from 2 MiB to 256 KiB and `AnonHugePages` from 2 MiB to zero.
Immediate dense refill incurred 448 minor faults and remained base-page-backed
at the immediate observation despite renewed `PREFER` advice.

The paired whole-chunk path reduced RSS from 2 MiB to zero, then incurred one
minor fault and immediately regained 2 MiB of huge backing on dense refill.
Retaining either shape caused zero reuse faults. These results favor reclaiming
complete empty chunks and imposing a stronger pressure/age threshold on holes
around a survivor. They do not yet select that threshold.

The delayed observation in
[retention-delay.md](../experiments/retention-delay.md) found that the same
densely refilled range eventually regained 2 MiB of huge backing after 30
seconds on this host. That asynchronous recovery occurred after the immediate
448 faults and is not a portable latency guarantee. Eight churn cycles repeated
the 448 faults every time sparse holes were reclaimed.

The [full retained-ceiling workload](../experiments/retention-ceiling.md)
confirms the favorable whole-chunk case across eight chunks: retaining N chunks
preserves exactly N huge pages, while each reclaimed full chunk immediately
refills with one huge-page fault and regains huge backing.

The [targeted pageout workload](../experiments/targeted-pageout.md) shows that
kernel selection matters independently of allocator retention state. Whole-THP
lazy pageout returned zero and regained 32 MiB of huge backing after 16
write-only faults. Retained-dirty pageout preserved contents and used 16 faults
but did not immediately regain huge backing. Pressure policy must therefore
observe refill behavior rather than assume retained THP identity survives
kernel reclamation.

## Remaining policy work

The success flags record huge-page preference, not current physical backing.
Phase 6 still
needs portable telemetry, collapse/split counters where available, broader
delayed-collapse profiles, and end-to-end TLB measurements. Before advising
less-than-full chunks, benchmarks must compare live density, collapse rate,
page faults, and expected reuse interval.

Reclamation policy should normally retain the preference for a dense chunk.
When a chunk becomes persistently sparse and hole reclamation is worthwhile, a
maintenance path may apply `AVOID` to a huge-aligned range before partial
discard/decommit. That demotion must remain outside free and must be measured;
the current allocator uses `AVOID` only when preparing the first sparse medium
container; it does not yet demote an existing dense range. Large retained
prefixes preserve a successful preference fact and do not repeat the syscall
until they grow;
uncommitted stride tails are never advised. Whole-huge-page discard, adaptive
promotion thresholds, NUMA interaction, and explicit huge pages remain separate
roadmap checkpoints.
