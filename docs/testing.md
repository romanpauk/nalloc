# Testing nalloc

The tests use [ntest](https://github.com/romanpauk/ntest), which the build
fetches when `BUILD_TESTING` is `ON` (the default). They use the ordinary
ntest macros, `NTEST`, `NTEST_F`, `NTEST_CHECK_*` and `NTEST_REQUIRE_*`,
without a custom assertion layer.

## Running the tests

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

`heap_test` also runs on its own. It takes ntest's options, for example a
regular expression that selects cases, or `--repeat` and `--shuffle`:

```sh
build/nano-dev/heap_test '^Heap\.Remote'
build/nano-dev/heap_test --repeat 30 --shuffle
```

Run the shuffled repetition, and the `sanitize` and `tsan` presets, after a
change to threads, spans or retention.

The tests are C++20 and build with GCC or Clang. They include only the
public header, [src/heap.h](../src/heap.h), with C linkage through
[tests/support.h](../tests/support.h). Release builds keep every check.

## The API tests

`heap_test` runs the cases in [tests/heap.cc](../tests/heap.cc). They call
the API in `heap.h` directly, and most cases use an explicit heap of their
own. CTest registers each case as a separate test. A separate CTest entry,
`heap-size-environment`, runs the case that reads `NALLOC_HEAP_SIZE` with the
variable set.

The cases cover these areas:

- **Size classes and alignment:** the size classes and their spacing, and
  alignment through 1 GiB.
- **The API:** `calloc` and `realloc`, failures and `errno`, and `NULL`.
- **Reuse:** the order in which freed slots come back, the large run a
  thread keeps, and fresh memory that stays untouched, checked with
  `mincore`.
- **Growing and shrinking:** large runs and big slots that grow in place, and
  objects that shrink.
- **Retention:** free blocks given back after the delay, `heap_retain`, big
  slots that give their pages back, and huge pages that go back whole.
- **Threads:** frees from other threads and the reuse of those slots, spans
  that exited threads abandon, and empty spans reused by other classes,
  after a collection and after idling.
- **Concurrency:** concurrent claims of runs of blocks, and a stress test in
  which six threads exchange blocks. A version of the allocator that skips
  the check of taken bits crashes the claims test.
- **Heaps:** independent heaps, destruction, and sized heaps: their budget,
  their limits on alignment and run size, and `NALLOC_HEAP_SIZE`.
- **Fork:** the process heap through `fork` while another thread allocates;
  a child that adopts and reuses the memory of threads that do not exist in
  it; and 30 forks while four threads churn, in which each child allocates,
  checks and frees.

## The preload tests

These programs run twice, once under the system allocator and once under
`libnalloc.so` through `LD_PRELOAD`:

| Program | CTest entries | What it checks |
|---|---|---|
| `malloc_test` | `malloc` | The malloc family and C++ `new` and `delete`, from [tests/malloc.cc](../tests/malloc.cc). |
| `malloc_probe` | `malloc-probe`, `malloc-sparse-probe` | The footprint probe, in both modes. |
| `pressure_probe` | `pressure-probe`, `pressure-probe-threads` | A short allocation-pressure run, with one and four threads. |
| `thread_probe` | `thread-probe` | Memory of threads that come and go. |

Each entry has a `-system` and a `-nalloc` variant. `malloc_test` and
`malloc_probe` also check that the preloaded library really provides
`malloc`, `free`, `calloc` and `realloc`. In the `benchmark` preset,
`nalloc_bench-smoke` runs every benchmark case once in the same two ways.

[Benchmarks](benchmarks.md) describes the probes, and the duplicate check in
`experiments/duplicates.c`, which CTest does not run.

## Sanitizers

The `sanitize` preset (AddressSanitizer and UndefinedBehaviorSanitizer) and
the `tsan` preset (ThreadSanitizer) build the same API tests against an
instrumented allocator. They do not build the preload library or the preload
tests, because the sanitizer runtimes replace `malloc` themselves.

## Continuous integration

[.github/workflows/ci.yml](../.github/workflows/ci.yml) builds the `dev`,
`release`, `sanitize` and `tsan` presets with GCC 14 and 15 and Clang 20 and
22, on Ubuntu 26.04 for x86_64 and arm64, and runs the tests one at a time.
The x86_64 Clang 22 jobs also run the `check` target in `dev` and the
shuffled repetition of `heap_test` in `release`. A separate job builds the
benchmarks and runs `nalloc_bench-smoke`.

[.github/workflows/bench.yml](../.github/workflows/bench.yml) runs a quick
benchmark run on every push to master and every pull request, and compares it
with the latest master run. The single-thread cases fail the run when memory
use, or the instruction count where the runner can count it, regresses. The
cases with several threads and the two probes are reported but do not fail
it, because their memory varies between runs of the same code on shared
runners. Times are not checked.
