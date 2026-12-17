# Correctness tests

ntest is fetched when `BUILD_TESTING=ON` (the default). Tests use ordinary `NTEST`/`NTEST_F`, `NTEST_CHECK_*`, and `NTEST_REQUIRE_*`; there is
no custom assertion layer.

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
build/nano-dev/heap_test '^Heap\.Remote'
build/nano-dev/heap_test --repeat 30 --shuffle
```

`heap_test` (67 cases) exercises the C API in [heap.h](../src/heap.h) directly,
each case in its own explicit heap. It covers size classes and their spacing,
alignment through 1 GiB, calloc/realloc, failure and errno behavior, recycling
order, the kept large run, untouched fresh memory (via `mincore`), retention,
frees from other threads and their reuse, concurrent claims of runs of blocks (a mutant that skips the check of taken bits crashes it), abandoned spans of exited threads,
large runs growing in place, cross-class reuse of empty spans (after collection and after idling), heap
independence and destruction, sized heaps (their budget, the alignment and run limits,
and `NALLOC_HEAP_SIZE`, which its own CTest entry sets), and a six-thread block-exchange stress. One case
runs the process heap through `fork` while another thread allocates; one checks that a
child adopts and reuses the memory of threads that do not exist there, and one forks
30 times while four threads churn and has each child allocate, check and free.

`malloc_test` (which also covers C++ `new` and `delete`) and `malloc_probe` run twice, against the system allocator and
against `libnalloc.so` through `LD_PRELOAD`, and check that the preload actually
provides malloc/free/calloc/realloc. Release builds retain all assertions.

The allocator is C17. The tests compile as C++20 with GCC or Clang and include
only the public header, with C linkage, through [support.h](support.h). The
`sanitize` (ASan/UBSan) and `tsan` presets build the same tests against an
instrumented core; the preload library is not built there because the sanitizer
runtimes own malloc interposition.
