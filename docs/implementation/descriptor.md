# Dense page descriptor encoding

Status: production eight-byte slab, prepared-run-start, and large routing
encoding; exact `PAGE_RUN` kind retired, 2026-08-26

## Scope

Every payload page has one arithmetically mapped eight-byte descriptor in a
separate metadata region. The record contains immutable routing and
classification data only. It contains no occupancy count, freelist link,
remote-return state, payload pointer, or other mutable allocation bookkeeping.

Current live encodings are:

```text
SLAB, kind 1
  bits  4..9   class ID
  bits 10..18  chunk-local anchor
  bits 19..50  owner token
  bits 51..57  shape ID
  bits 58..63  flags

LARGE, kind 3
  bits  4..35  anchor page ID
  bits 36..55  zero/reserved
  bits 56..63  flags

PREPARED_RUN, kind 8
  bits  4..12  page count minus one
  bits 13..44  requested bytes
  bits 45..46  flags
  bits 47..63  zero/reserved
```

`UNUSED=0`, `INTERNAL_GUARD=4`, `RETAINED=5`, and `QUARANTINED=6` are canonical
fieldless values. Kind 2 was the former exact page-run span encoding and is now
noncanonical. A prepared-run descriptor exists only at the allocated run
start; continuation pages remain `RETAINED` but reserved in the isolated
unit-slab page bitmap.

## Construction and routing

CMake generates the slab/large shifts and masks and compile-time assertions
cover all 64 bits without C bitfields. Prepared-run fields use fixed explicit
masks with the same assertions. Checked constructors reject out-of-range values
without modifying output. Inline extraction is allowed only after kind routing
or a checked boundary established canonical state.

The slab anchor is a strong chunk-local page ID. Prepared-run count is 1..512,
matching one 2-MiB chunk at 4-KiB pages; requested bytes fit 32 bits, which is
well above the current 1-MiB medium cutover. Large size remains authoritative
in its external head, so the dense large count field is zero.

## Ownership and lifecycle

The owner publishes complete initialized descriptors only after metadata and
payload prerequisites succeed. Slab publication repeats one immutable value
over its exact page range. Prepared medium allocation writes one start record.
Large publication uses its dedicated multi-chunk descriptor mechanism.
Retirement publishes `RETAINED` before logical bitmap availability. Uncertain
payload state publishes `QUARANTINED` and remains unselectable.

Normal free loads descriptors but never touches payload bytes. Owner-local
descriptor writes are ordinary single-writer stores; remote frees write only
the separate atomic return bitmap. Descriptor pages remain committed when
payload pages are discarded or decommitted.

## Evidence

Tests freeze all numeric encodings, size, masks, bounds, sentinels, retired kind
2 rejection, randomized slab routing, final-chunk reconstruction, prepared-run
limits, and unchanged outputs. `descriptor_benchmark.cpp` measures current slab
routing and structural validation only. Historical page-run route numbers in
the 2026-08-24 raw artifact are retained as history, not a current benchmark.
