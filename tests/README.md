# Correctness tests

GoogleTest 1.17.0 is fetched by archive SHA-256 when `BUILD_TESTING=ON` (the
default). Tests use ordinary `TEST`/`TEST_F`, `ASSERT_*`, and `EXPECT_*`.
Internal suites use `GTest::gtest_main`; `malloc_test` links `GTest::gtest` and
checks allocation bindings before entering GoogleTest. There is no custom
assertion layer.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
ctest --preset dev -R '^Owner\.'
build/nano-dev/range_test --gtest_filter='Range.Remote*'
build/nano-dev/owner_test --gtest_shuffle --gtest_repeat=3
```

CTest discovers 78 internal cases individually: thirteen range, fourteen provider,
eight span/lookup, six ownership, and thirty-seven heap cases. Five internal
footprint probes plus two runs each of `malloc_test`, the default `malloc_probe`,
and `malloc_probe --sparse` bring the Linux Debug total to 89 checks. The benchmark
preset adds four internal and two preload Google Benchmark smoke tests, making
95 checks.
Fixtures reset the pause, failure-injection, and
contention counters before each case so shuffled/repeated execution works in
one process. Release builds retain all assertions. Slot-index arithmetic is checked against
ordinary division across every supported stride and boundary indices through
UINT32_MAX, including byte offsets above 4 GiB. Unsupported span geometries are
rejected before backing is acquired; page-crossing and retyping tests use the
supported non-power-of-two strides.

The allocator remains C17. These internal tests compile as C++20 with Clang,
including the actual C structures through [support.h](support.h) with C linkage.
Clang supports `_Atomic` and `_Alignas` in C++ with C semantics, as documented in
its [language extensions](https://releases.llvm.org/22.1.0/tools/clang/docs/LanguageExtensions.html#c-keywords-supported-in-all-language-modes).
Tests do not replace C atomic members with `std::atomic` or mirror their layouts.
Clang's C11 extension warnings are disabled only for test targets; the private
flexible-array declaration has a local C99 diagnostic suppression. C++ library
headers are included before C's atomic macros to avoid name collisions.

Link-time wrappers inject VM errors and pause publication, return, adoption,
or trim without adding production hooks. Worker checks use Google's nonfatal
assertions where they must finish a handoff. Fatal assertions guard setup and
pointer use in void test bodies/helpers. A small signature adapter lets void
worker functions use these assertions with pthread entry points; GoogleTest
still reports the failures directly. CTest limits each case to 60 seconds.
The core ordering argument and these tests are not a formal concurrency proof.

The `sanitize` preset enables ASan/UBSan and `tsan` enables ThreadSanitizer for
our C/C++ targets. Use the same configure/build/test sequence with either name;
add `-DNALLOC_BUILD_BENCHMARKS=ON` to check the benchmark drivers. Upstream Google
libraries are not instrumented by this project's sanitizer option. An existing
GoogleTest checkout can be supplied with
`-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest`.

Sanitizer builds omit the preload library and public allocation programs:
ASan/TSan own malloc interposition. They validate the explicit C core, including
registration reentry, rather than pretending to instrument replacement payload.
The shared allocator uses full LTO; the internal archive keeps ordinary object
files so link-time fault injection and paused-operation wrappers cannot be
optimized away. Public GoogleTest cases exercise the actual LTO library through
LD_PRELOAD. `NALLOC_LTO=OFF` is also supported and checked with the same binary.
The routing regression keeps an allocation live in one root while retyping and
trimming another, alternates capacity queries between them, and detaches/reuses
the thread record. Existing heap-switching, remote-return and registration
tests also exercise the specialized path and cached routing geometry. Another
case alternates live allocations in two registered heaps with native and 64-KiB
pages, checking capacity and payload across fixed/variable sizes, nonzero page
indices and multiple roots. The new public
benchmark's rolling and handoff loops were separately instrumented with TSan,
using the sanitizer allocator, to check their own synchronization.
Page routes now contain atomic descriptor pointers; the owner suite checks that
retirement clears them to `nullptr`. The existing retyping, page-crossing and
concurrency cases exercise publication and lifetime of those pointers.

## Standard allocation API through LD_PRELOAD

The same `malloc_test` executable runs eight GoogleTest cases with glibc and
nalloc in CTest. CMake launches child processes with a cleared preload for
glibc and an explicit library/expected-provider pair for nalloc. The executable
has no nalloc dependency or allocator-specific allocation calls. Other libraries
can be selected with the same environment variables; no rebuild is needed.

Coverage includes pre-main allocation and late destruction, size/alignment,
data-preserving resize and failed resize, dirty calloc reuse and overflow,
POSIX/legacy alignment, returns after owner exit, concurrent resizing, thread
churn, and TSD destructor allocations. The internal registration test injects a
recursive calloc during `pthread_setspecific`, including registration failure
after the nested allocation has succeeded.

Legacy-family binding is checked before calling functions that could otherwise
return a foreign pointer. Small requests accept size-appropriate alignment;
nalloc's stronger 16-byte guarantee remains covered by the internal suite.
Linux overflow tests require ENOMEM, capturing errno immediately after the call.
They deliberately expose compatibility differences in the tested alternatives;
see the [recorded results](../measurements/2026-09-07-preload/README.md).

[The test clang-tidy configuration](.clang-tidy) ignores macro expansion when
counting cognitive complexity; Google's assertions supply substantial internal
control flow. Other inherited checks remain enabled, including the C++ leak
checker. The previous runner-specific analyzer exception has been removed.

Set `BUILD_TESTING=OFF` and `NALLOC_BUILD_BENCHMARKS=OFF` for a C-only allocator
build without either Google dependency or the test compiler requirements.

`Block.FixedObjectsCrossPages` fills two- and four-page fixed spans with 80- and
176-byte objects, including objects crossing a native-page boundary. It checks
routing at both ends, mixed local/posted returns, and a last survivor preventing
retirement. Heap ownership and alignment tests derive their setup from the span
geometry so they continue to exercise older spans and alignment gaps when policy
changes. The sparse public probe keeps survivors live across reuse for another
size and verifies their contents before returning them.

Heap tests cover every small size, variable boundaries, overflow, simulated wide
native pages, heap switching, record reuse, mapping/registration failures,
80 simultaneously registered threads, ordinary return and pthread_exit,
finite destructor reentry, a paused record claim, mixed lifetimes, concurrent
returns/trim, and repeated refill without unbounded backing growth.
Two pthread-key fault wrappers use Clang's `disable_sanitizer_instrumentation`:
TSan itself calls them before its tracing state exists. Their failure controls
remain atomic; the allocator and all other wrappers stay instrumented.

The 80-thread record-group test parks registered workers on a C++20 latch.
Busy polling a shared byte caused starvation inside TSan's atomic-store
interceptor during repeated runs; captured stacks put every worker in the test
wait loop, with allocation already complete. Allocation/record claims still race
before the latch wait. The paused-claim progress test remains independent.

Retention tests reconcile the retained counter with free warm bits, check byte
rounding and warm preference across roots, reuse partially warm large runs,
retry failed discard, and exercise a paused return before page publication.
A paused warm search is trimmed before its claim to verify stale hints cannot
subtract nonexistent credits. Four allocating threads run alongside force trim
with a finite budget. Heap collection tests keep live hints and payload intact,
and prove a free-only collector needs no TLS registration.

Allocation API tests cover checked calloc overflow and dirty reuse without
zeroing slot padding, zero-size rules, usable-capacity reads, fitting and moving
realloc, preserved data after real mapping failures, and normalized resource
errors. Alignment tests keep peers live across every power of two through
4 MiB and simulated native-page sizes from the host's size through 64 KiB.
They reuse aligned gaps inside a span with an unaligned base, then fill the
remaining space through the ordinary allocator. A cross-thread resize runs
while the owner allocates and collects. A mincore check proves that allocation,
capacity queries, and fitting resize leave cold payload untouched; one-byte
calloc makes exactly one native payload page resident.
A separate 32-MiB allocation on the 4-KiB host activates only one span-metadata
page: unused length pages remain cold. That regression test fails with two
resident pages against the initial metadata layout saved with the measurement.

The range oracle checks origin-adjusted alignment against individual candidate
indices: all 256 occupancy maps of eight units, all origins for alignments
1..16, counts 1..9, plus random multiword maps and full-width origins. The
original zero-origin exhaustive and concurrency tests remain enabled.

Fixed spans additionally exercise capacities 0 through 8,193 around word and
summary boundaries. A first-fit oracle checks interleaved aligned allocations,
local frees, and delayed remote collection. Exact-sized map arrays expose tail
accesses to sanitizers; filling, returning, and refilling checks summary
transitions and the oversized-span scan fallback.

The owner-only emptiness test keeps a survivor in the final bitmap word, posts
its return without collecting, then drains it. It covers fixed tail sentinels,
stale variable lengths and zero-capacity spans. Block and owner tests verify
occupancy and safe retirement directly after removal of the redundant live
counter; existing race tests still force immediate recycling after remote return.

Root-routing coverage simulates native pages through 64 KiB, checks both mapping
bounds, and activates multi-page spans at a nonzero metadata-slot index. It
verifies lookup at both ends of every object, alternating local and remote
returns, then retypes the same pages across arbitrary fixed strides and variable
page strides. This exercises cached root geometry without relying on the host's
native-page size or power-of-two fixed classes.

Heap ownership tests verify immediate local return to older fixed and variable
spans, distinct tokens across more than one thread-record group, clearing on
exit, and a recycled record returning to a span held by an explicit adopter.
A registered remote thread races returns against detach and record reuse.
Cold-start coverage injects mapping failure, then releases four threads with
null heap snapshots into the shared allocation slow path. The process heap
persists until exit, so this cold-start case skips subsequent in-process repeats;
CTest runs it in its own fresh process.

Default-entry coverage alternates process and explicit heaps across periodic
maintenance, preserving live contents and checking pool ownership. Two more
cases recycle the process thread record after detach or failed registration
with a successful recursive calloc. An explicit adopter holds the old span,
so returning its survivor must post remotely even when the record is reused.
These cases now exercise the cached process context through the NULL/default
selector and require no production test hooks. Another case covers default
calloc, size queries, fitting/moving realloc and alignment, then returns objects
across an explicit-heap switch and process-record detach. It verifies immediate
local occupancy updates, delayed remote collection and no free-only registration.
Every small request also checks its exact class stride against an independent
list of the 24 supported sizes.

Variable-run candidate coverage checks every starting offset around bitmap
boundaries, partial capacities, obstructed candidates and 1/2/17/63/64/65-unit
requests against the independent first-fit oracle. Length sentinels verify that
only a successful allocation's start is written. The existing concurrent return
tests exercise advisory empty polling with both fixed and variable spans.

The block lifetime test covers both checked close and direct retirement after
collection proves emptiness. It pauses a remote thread before or after its final
return, then recycles a variable span into a fixed span while the returning
thread can still be paused. The new object must remain intact after it resumes.
Standalone range tests pass their occupancy maps explicitly, keeping the same
independent first-fit oracle and fixed/variable lifetime coverage.

Owner publication tests also check the pending-abandonment count while exit is
paused, after adoption, and after the remaining publications complete. Concurrent
adoption, retyping, trim and exit tests require the count to return to zero when
all spans have been reclaimed.

Reusable-span coverage fills many spans, returns holes in older spans, and
requires those addresses to be reusable while their peers stay live. It then
collects and trims with both empty and partially occupied queued spans, retypes
backing to a smaller class, and checks all surviving payload. Another two-thread
case frees into an unregistered foreign heap, destroys that heap while the
freeing thread is paused, and resumes queries and free on its own live heap.
This catches root hints that escape the registration lifetime.

Inline fixed-state tests pass no external occupancy map at capacities 1, 2, 63
and 64. They exercise exhaustion, local and delayed remote returns, collection,
and aligned requests against that same state. The concurrent range helper also
runs with a 64-slot fixed span. A heap regression keeps small allocations on
their hit path and requires allocation 256 to collect and retire an empty large
span, checking that the countdown preserves periodic maintenance.
