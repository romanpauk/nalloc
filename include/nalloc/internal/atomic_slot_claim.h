#ifndef NALLOC_INTERNAL_ATOMIC_SLOT_CLAIM_H
#define NALLOC_INTERNAL_ATOMIC_SLOT_CLAIM_H

#include <stdbool.h>
#include <stdint.h>

#define NALLOC_ATOMIC_SLOT_CLAIM_CAPACITY UINT16_C(256)
#define NALLOC_ATOMIC_SLOT_CLAIM_WORDS UINT8_C(4)

#if !defined(__cplusplus)
#include <stdatomic.h>

typedef _Atomic uint64_t nalloc_atomic_slot_claim_word;
typedef _Atomic uint32_t nalloc_atomic_slot_claim_summary;

typedef struct {
  uint64_t available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS];
  uint16_t slot_count;
  uint16_t available_count;
  uint32_t nonempty_word_mask;
  uint8_t word_count;
} nalloc_atomic_slot_claim_snapshot;

static inline uint8_t nalloc_atomic_slot_claim_word_count(uint16_t slot_count) {
  return (uint8_t)((slot_count + UINT16_C(63)) / UINT16_C(64));
}

/* Domain wrappers validate every argument before entering this unchecked
 * shared mechanism. mapped_value receives base + slot * stride. */
bool nalloc_atomic_slot_claim_initialize_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count);
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool nalloc_atomic_slot_claim_try_mapped_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot_count,
    uint8_t word_count, uint16_t start_slot, uint32_t mapped_base,
    uint32_t mapped_stride, uint32_t *mapped_value);
bool nalloc_atomic_slot_claim_try_exact_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot);
bool nalloc_atomic_slot_claim_release_unchecked(
    nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    nalloc_atomic_slot_claim_summary *nonempty_word_mask, uint16_t slot);
bool nalloc_atomic_slot_claim_has_available_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    uint8_t word_count);
void nalloc_atomic_slot_claim_snapshot_read_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask,
    uint16_t slot_count, uint8_t word_count,
    nalloc_atomic_slot_claim_snapshot *snapshot);
bool nalloc_atomic_slot_claim_is_canonical_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask,
    uint16_t slot_count, uint8_t word_count);
bool nalloc_atomic_slot_claim_atomics_are_lock_free_unchecked(
    const nalloc_atomic_slot_claim_word
        available_words[NALLOC_ATOMIC_SLOT_CLAIM_WORDS],
    const nalloc_atomic_slot_claim_summary *nonempty_word_mask);
// NOLINTEND(bugprone-easily-swappable-parameters)

#endif

#endif
