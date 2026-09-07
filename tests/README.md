# Correctness tests

GoogleTest 1.17.0 runs the correctness scenarios. CMake fetches its archive by
SHA-256 when `BUILD_TESTING=ON` (the default); Google Mock and upstream test
installation are disabled. The allocator and scenario bodies compile as C17.
Only the shared [runner](main.cc) is C++17. No C atomic structure crosses the
language boundary: [cases.h](cases.h) exports names and plain function pointers.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
ctest --preset dev -R '^block\.'
build/nano-dev/range_test --gtest_filter='range.Remote*'
```

CMake uses GoogleTest discovery, so CTest lists each of the 20 scenarios:
seven range, eight provider, and five span/lookup cases. The three Linux
footprint probes remain separate CTest programs. The benchmark preset adds
three Google Benchmark smoke tests, making 26 CTest checks on Linux.

The runner registers each C scenario with `testing::RegisterTest` and runs it
inside `ASSERT_EXIT` using Google's `threadsafe` re-exec mode. A scenario must
exit successfully. The shared C `CHECK` helper prints its source location and
expression, then aborts on failure. This also makes a failed check in a pthread
worker a GoogleTest failure; the runner can continue with the remaining cases.
These are process assertions around C scenarios, rather than C++ assertions
rewritten over C atomic state. Release builds keep every check enabled.

Each scenario starts with fresh process state. Link-time wrappers inject VM
failures and pause publication, search, return, or trim at controlled points.
They introduce no production hooks. The block lifetime case pauses a remote
return both before and after its final atomic operation while the owner closes
and retypes the span. Concurrent cases check payload contents during trim.

The `sanitize` preset enables ASan/UBSan and `tsan` enables ThreadSanitizer for
our C/C++ targets. Run the same configure/build/test sequence with either name;
add `-DNALLOC_BUILD_BENCHMARKS=ON` to include the benchmark drivers. Upstream
Google libraries are not instrumented by this project's sanitizer option.
For an existing dependency checkout, CMake accepts
`-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest`.

Two narrow clang-tidy exceptions apply to the shared runner: the process
assertion macro exceeds the cognitive-complexity threshold, and the C++ leak
checker misdiagnoses ownership transfer from Google's registration factory to
its registry. The former has a local suppression; the latter is disabled only
for `tests/main.cc` in [quality.cmake](../cmake/quality.cmake). Core checks are
unchanged.

Set both `BUILD_TESTING=OFF` and `NALLOC_BUILD_BENCHMARKS=OFF` to build the
allocator with only C and without fetching Google dependencies.
