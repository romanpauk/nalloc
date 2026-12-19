# nalloc

A small C17 allocator for Linux, macOS and FreeBSD (`src/`,
`include/nalloc/nalloc.h` its API, `preload.c` the malloc ABI on Linux and
FreeBSD). Goals, in order: minimal code, speed above
jemalloc/tcmalloc/mimalloc, comparable RSS.
[docs/architecture.md](docs/architecture.md) explains how it is built and why,
[docs/design.md](docs/design.md) is the reference for the structure and its
limits, and [docs/decisions.md](docs/decisions.md) gives the measured
comparisons behind each choice. Read all three, in that order, before changing
the allocator.

## Code size is a budget

Size is the source lines and the preload `.text` that the `size` step of the
`check` target and the release build print. Both must not grow without a stated
reason.

- Report before and after for every change to `src/`: `wc -l src/*` and the
  `.text` lines printed by `cmake --build --preset release`. State the delta in
  your summary, even when it is zero.
- Lines are physical lines of `src/*.c`, `src/*.h` and `include/nalloc/*.h`
  (what `cmake/size.cmake` counts). Comments count. Do not shrink the number by
  minifying, packing several statements per line, or moving code into a header,
  `tests/` or `experiments/`.
- Delete before you add. Look first for what a change makes obsolete: a special
  case, a parameter, a field, a fallback. A change that adds lines needs a
  measured gain that justifies them; say what the gain is.
- No new layer, file, type or abstraction for a single caller. No API in `src/`
  that only tests use; test through `nalloc/nalloc.h`. The explicit-heap API in
  `nalloc/nalloc.h` (`nalloc_heap_create`, `nalloc_heap_destroy`,
  `nalloc_heap_detach`, `nalloc_heap_collect`, `nalloc_heap_retain`,
  `nalloc_heap_reset`) is a
  product feature for embedders: `preload.c` does not call it, and the tests
  must keep covering it.
- A feature that costs lines and has no measured or required use is a candidate
  for removal, not for polish. Ask before adding options, tunables or modes.
- Cleverness that saves instructions but costs code is rejected unless the
  counters show it. Two variants that measure the same: keep the shorter one.
- Prefer the simpler mechanism when the measured difference is within noise.

## Performance

- Compare with hardware counters, never wall clock alone: pinned,
  interleaved runs of old and new library, best of three or more
  (`nbench ab -v old=... -v new=... -c CASES -r 5`, or `-v base=git:REF`).
  The cases count user-mode instructions, cycles and misses themselves. This host drifts up to
  2x between minutes, and multi-thread results by 30%. A claim needs same-session
  A/B numbers.
- Check the whole range, not one size: 16, 176, 2048, 8192, 65537, 1000000 bytes,
  batch and rolling; plus the hand-off, phase, RSS and `pressure_probe` runs when a
  change touches spans, remote frees or retention. Judge a retention change by CPU
  time and resident/live together, never by one. The method is in
  `docs/benchmarks.md`.
- Local hot paths (allocate, and free of the caller's own slot) take no lock, no
  atomic RMW and no shared cache line; remote frees into one word are gathered
  and posted with one atomic OR. Count
  instructions before and after: a fix that adds instructions to a hit is wrong
  unless it removes a miss.
- Layout moves cycles more than most edits. `-falign-functions=64` is on for that
  reason; do not compare across builds that differ in flags or LTO.
- Instrumented builds (sanitize, tsan) are correctness checks only.
- Keep raw experiment output and probes in `measurements/`, and reports in
  `build/reports/` (`nbench run`), both git-ignored: never commit
  benchmark or size numbers, in results, docs or commit messages. Put the
  numbers that matter in your summary, including what did not work and why;
  `docs/design.md`, `docs/decisions.md` and commit messages state a change and
  why in words.

## Invariants worth knowing before editing

- Pointer to span is `route[(p - base) >> 16]`; foreign pointers and NULL fall out
  of the address check. Anything that breaks that breaks `free`.
- A free by the owner writes only its own thread record (recycle stack) or its own
  span; a free by another thread only posts bits, gathered per word, and never
  touches the span otherwise.
- Nothing is written into freed objects: free slots are bits (`loc`, `ret`,
  `mask`), never a list through freed memory.
- Spans are 16 slots or one block; alignment rounding depends on class sizes
  being multiples of the alignment and spans starting on a block. Big strides are
  a cache line longer than their size, so aligned requests beyond 64 bytes in big
  classes use the thread's unpadded spans (`plain`).
- Registration copies the whole thread record, which shares the slot's first
  page with the first lanes; a lane is cleared only when its class is first
  used, since clearing all lanes touches every page of them. Keep resident
  memory per thread near 70 KiB for ten classes.

## Workflow

```sh
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
cmake --build --preset dev --target check     # format, clang-tidy, size
cmake --preset release && cmake --build --preset release   # prints .text
```

Also run `sanitize` and `tsan` presets and
`build/nano-dev/heap_test --repeat 30 --shuffle` for changes to threads, spans
or retention. Tests use only the public API in `include/nalloc/nalloc.h`; add a
case in `tests/heap.cc` for every behavior change and every bug fixed. Format
with the `format` target (LLVM style, 80 columns); C17, `-Wconversion -Werror`.

- Update `docs/design.md` when the structure or limits change, and
  `docs/decisions.md` when the reasons for a choice change; keep both short and
  true. Do not leave a claim in the docs that you did not measure. Do not
  present nalloc as a new algorithm, or as faster than other allocators outside
  the workloads in `benchmarks/`.
- Documentation (README, `docs/`, comments) describes the code as it is now.
  Never record history: no "replaced", "formerly", "earlier version", "went from
  X to Y", no comparison with removed code, no changelog. State what the design
  is and what dropping a part would cost. History belongs in commit messages.
- Commit only when asked. Do not skip hooks or checks to make a run pass; if a
  check fails, say so with the output.
