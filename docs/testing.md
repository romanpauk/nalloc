# Testing nalloc

The tests use [ntest](https://github.com/romanpauk/ntest), which a standalone
build fetches when `BUILD_TESTING` is `ON` (the default). They use the standard
ntest macros, `NTEST`, `NTEST_F`, `NTEST_CHECK_*` and `NTEST_REQUIRE_*`,
without a project-specific assertion layer.

## Running the tests

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

`heap_test` also runs standalone and accepts the ntest command-line
options, for example a regular expression that selects cases, `--repeat`
and `--shuffle`:

```sh
build/nano-dev/heap_test '^Heap\.Remote'
build/nano-dev/heap_test --repeat 30 --shuffle
```

Run the shuffled repetition, and the `sanitize` and `tsan` presets, after
any change to threads, spans or retention.

The tests are C++20 and build with GCC, Clang or MSVC. They include only the
public header
[include/nalloc/nalloc.h](../include/nalloc/nalloc.h), with C linkage through
[tests/support.h](../tests/support.h). Release builds keep every check
enabled.

## The API tests

`heap_test` runs the cases in [tests/heap.cc](../tests/heap.cc). The cases
call the API in `nalloc/nalloc.h` directly, and most of them create their own
explicit heap. `ntest_discover_tests` registers each case as a separate
CTest test. A separate CTest test, `heap-size-environment`, runs the case
that reads `NALLOC_HEAP_SIZE` with the variable set.

The cases cover these areas:

- **Size classes and alignment:** the size classes and their spacing, and
  alignment up to 1 GiB.
- **The API:** `calloc` and `realloc`, failures and `errno`, and `NULL`
  arguments.
- **Reuse:** the order in which freed slots are reused, the spare large run
  of a thread, and fresh memory that remains untouched, verified with
  `mincore`.
- **Growing and shrinking:** in-place growth of large runs and big slots,
  and shrinking objects.
- **Retention:** page release after the retention delay, `nalloc_heap_retain`,
  page release of free big slots, and release of whole huge pages.
- **Threads:** remote frees and the reuse of those slots, spans orphaned by
  exited threads, and empty spans reused by other size classes, after a
  collection and after an idle period.
- **Reset:** `nalloc_heap_reset` over repeated rounds of one heap, the
  refusals for the process heap and for another registered thread, a heap with
  no thread registered, spans of detached threads, remote frees not yet taken
  in, and the retention delay of the freed memory.
- **Concurrency:** concurrent claims of block runs, and a stress test in
  which six threads exchange blocks. The claims test crashes an allocator
  variant that skips the check of taken bits.
- **Heaps:** independent heaps, destruction, and sized heaps: their size
  limit, their limits on alignment and run size, and `NALLOC_HEAP_SIZE`.
- **Fork:** the process heap across `fork` while another thread allocates;
  a child that adopts and reuses the memory of threads that do not exist in
  it; 30 forks while four threads allocate and free concurrently, in
  which each child allocates, verifies and frees; slots queued to a thread
  that does not exist in the child; and, on x86-64 Linux, a fork at every
  instruction of another thread's free, in which the child detaches or reuses
  the slot beside the freed one.

## The preload tests

These programs run twice: under the system allocator, and under
`libnalloc.so` through `LD_PRELOAD`.

| Program | CTest tests | Coverage |
|---|---|---|
| `malloc_test` | `malloc` | The malloc family and C++ `new` and `delete`, from [tests/malloc.cc](../tests/malloc.cc). |
| `malloc_probe` | `malloc-probe`, `malloc-sparse-probe` | The footprint probe, in both modes. |
| `pressure_probe` | `pressure-probe`, `pressure-probe-threads` | A short allocation-pressure run, with one and with four threads. |
| `thread_probe` | `thread-probe` | The memory footprint of short-lived threads. |
| `floor_probe` | `floor-probe` | The resident memory per thread that holds a few objects. |

Each name has a `-system` and a `-nalloc` variant. `malloc_test` and
`malloc_probe` also verify that the preloaded library provides `malloc`,
`free`, `calloc` and `realloc`. In the `benchmark` preset,
`nalloc_bench-smoke` runs every benchmark case for one iteration under both
allocators.

[Benchmarks](benchmarks.md) describes the probes, and the duplicate check in
`experiments/duplicates.c`, which CTest does not run.

## Sanitizers

The `sanitize` preset (AddressSanitizer and UndefinedBehaviorSanitizer) and
the `tsan` preset (ThreadSanitizer) build the same API tests against an
instrumented allocator. They do not build the preload library or the
preload tests, because the sanitizer runtime interposes `malloc` itself.

## Continuous integration

[.github/workflows/ci.yml](../.github/workflows/ci.yml) builds the `dev`,
`release`, `sanitize` and `tsan` presets with GCC 14 and 15 and Clang 20 and
22, on Ubuntu 26.04 for x86_64 and arm64, and runs the tests serially. The
x86_64 Clang 22 jobs also run the `check` target in `dev` and the shuffled
repetition of `heap_test` in `release`. A separate job builds the benchmarks
and runs `nalloc_bench-smoke`.

The Windows jobs run `heap_test` and `model_test` with MSVC on x64 and
ARM64 in Debug, Release and AddressSanitizer builds. They repeat the Release
heap tests in shuffled order. The `heap-commit-limit` CTest entry runs in its own
Windows Job object with a commit limit, then checks that a failed allocation
leaves the original allocation and the free blocks usable.
On Windows the model bounds its large probes so they do not depend on the
machine's commit budget. A model failure prints the check, saves the replay
input, and exits with a failure status without opening a dialog.

[.github/workflows/bench.yml](../.github/workflows/bench.yml) runs the quick
benchmark suite on every push to master and on every pull request, and
compares the results with the latest master run. The single-thread cases
are a regression gate: a regression in memory metrics, or in instruction
count where the runner exposes hardware performance counters, fails the
job. The multi-thread cases and the two probes are reported but not gated,
because their memory metrics vary between runs of the same code on shared
runners. Times are not gated.
