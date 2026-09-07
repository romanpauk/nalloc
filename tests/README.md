# Correctness tests

GoogleTest 1.17.0 is fetched by archive SHA-256 when `BUILD_TESTING=ON` (the
default). Tests use ordinary `TEST`/`TEST_F`, `ASSERT_*`, and `EXPECT_*` with
`GTest::gtest_main`. There is no custom assertion layer or process wrapper.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
ctest --preset dev -R '^Owner\.'
build/nano-dev/range_test --gtest_filter='Range.Remote*'
build/nano-dev/owner_test --gtest_shuffle --gtest_repeat=3
```

CTest discovers 26 cases individually: seven range, eight provider, five
span/lookup, and six ownership cases. Four Linux footprint probes bring the
Debug total to 30 checks. The benchmark preset adds three Google Benchmark
smoke tests, making 33 checks. Fixtures reset the pause, failure-injection, and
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

[The test clang-tidy configuration](.clang-tidy) ignores macro expansion when
counting cognitive complexity; Google's assertions supply substantial internal
control flow. Other inherited checks remain enabled, including the C++ leak
checker. The previous runner-specific analyzer exception has been removed.

Set `BUILD_TESTING=OFF` and `NALLOC_BUILD_BENCHMARKS=OFF` for a C-only allocator
build without either Google dependency or the test compiler requirements.
