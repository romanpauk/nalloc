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

CTest discovers 57 internal cases individually: eight range, fourteen provider,
five span/lookup, six ownership, and twenty-four heap cases. Five internal
footprint probes plus two runs each of `malloc_test` and `malloc_probe` bring
the Linux Debug total to 66 checks. The benchmark preset adds four internal
and two preload Google Benchmark smoke tests, making 72 checks.
Fixtures reset the pause, failure-injection, and
contention counters before each case so shuffled/repeated execution works in
one process. Release builds retain all assertions.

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
