#ifndef NALLOC_INTERNAL_SMALL_SLABS_H
#define NALLOC_INTERNAL_SMALL_SLABS_H

#include "nalloc/internal/small_slab.h"
#include "nalloc/internal/small_slab_density.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_SMALL_SLABS_SLOT_COUNT                                          \
  ((size_t)NALLOC_SIZE_CLASS_COUNT + (size_t)UINT8_C(1))
#define NALLOC_SMALL_SLABS_SENTINEL_CLASS NALLOC_SIZE_CLASS_SENTINEL
#define NALLOC_SMALL_SLABS_REF_BYTES                                           \
  (NALLOC_SMALL_SLABS_SLOT_COUNT * sizeof(nalloc_slab_ref))
#define NALLOC_SMALL_SLABS_ID_BYTES                                            \
  ((size_t)NALLOC_SIZE_CLASS_COUNT * sizeof(nalloc_page_id))
#define NALLOC_SMALL_SLABS_BYTES                                               \
  ((NALLOC_SMALL_SLABS_REF_BYTES + NALLOC_SMALL_SLABS_ID_BYTES +               \
    sizeof(uint64_t) + (size_t)UINT8_C(7)) &                                   \
   ~(size_t)UINT8_C(7))
#define NALLOC_SMALL_SLABS_REORDER_MASK                                        \
  ((UINT64_C(1) << NALLOC_SIZE_CLASS_COUNT) - UINT64_C(1))
#define NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY                                 \
  ((uint16_t)NALLOC_PAGE_ARENA_CHUNK_CAPACITY * (uint16_t)NALLOC_CHUNK_PAGES)
#define NALLOC_SMALL_SLABS_REFILL_POLL_SLABS UINT8_C(4)
#define NALLOC_SMALL_SLABS_POLICY_MASK NALLOC_SMALL_SLABS_REORDER_MASK

/* Caller-owned thread-local policy data. Biased compact references keep zero
 * naturally exhausted, including before thread registration. C40 live class
 * slots plus one permanently exhausted non-small sentinel consume 164 bytes.
 * A reuse tail identifies an owner-only circular queue stored in existing
 * external local-record padding. The queue contains every slab except the one
 * in `slab[class]`, including full slabs awaiting remote returns. That slab's
 * otherwise-unlinked padding stores `remote_poll_page`, so density reorder
 * cannot restart discovery. A low C40 reorder bit requests density
 * sorting after local occupancy changes; all higher policy bits remain zero.
 * Placement must keep different threads' mutable tables from sharing lines. */
typedef struct {
  nalloc_slab_ref slab[NALLOC_SMALL_SLABS_SLOT_COUNT];
  nalloc_page_id reuse_tail[NALLOC_SIZE_CLASS_COUNT];
  uint32_t shared_slab_count;
  uint64_t policy_word;
} nalloc_small_slabs;

typedef struct {
  nalloc_page_id dense;
  nalloc_page_id empty;
  nalloc_page_id sparse;
  uint16_t dense_available;
  uint16_t sparse_available;
  uint16_t dense_count;
  uint16_t empty_count;
  uint16_t sparse_count;
  uint16_t reserved;
} nalloc_small_slabs_density;

#if defined(__cplusplus)
static_assert(NALLOC_SIZE_CLASS_COUNT <= 64U);
static_assert(sizeof(nalloc_small_slabs) == NALLOC_SMALL_SLABS_BYTES);
static_assert(NALLOC_SMALL_SLABS_REF_BYTES == 164U);
static_assert(NALLOC_SMALL_SLABS_ID_BYTES == 160U);
static_assert(offsetof(nalloc_small_slabs, shared_slab_count) == 324U);
static_assert(offsetof(nalloc_small_slabs, policy_word) == 328U);
static_assert(sizeof(nalloc_small_slabs_density) == 24U);
#else
_Static_assert(NALLOC_SIZE_CLASS_COUNT <= 64U, "reorder flags fit one word");
_Static_assert(sizeof(nalloc_small_slabs) == NALLOC_SMALL_SLABS_BYTES,
               "small slabs require exactly one slab reference per class");
_Static_assert(NALLOC_SMALL_SLABS_REF_BYTES == 164U,
               "C40 slab references and one sentinel remain compact");
_Static_assert(NALLOC_SMALL_SLABS_ID_BYTES == 160U,
               "the generated C40 reuse-tail array remains 160 bytes");
_Static_assert(offsetof(nalloc_small_slabs, shared_slab_count) == 324U,
               "the shared-slab count reuses the alignment word");
_Static_assert(offsetof(nalloc_small_slabs, policy_word) == 328U,
               "the policy word remains naturally aligned");
_Static_assert(sizeof(nalloc_small_slabs_density) == 24U,
               "density scan returns three compact slab IDs");
#endif

static inline uint64_t
nalloc_small_slabs_reorder_mask(const nalloc_small_slabs *slabs) {
  return slabs->policy_word & NALLOC_SMALL_SLABS_REORDER_MASK;
}

static inline uint16_t
nalloc_small_slabs_refill_poll_pages(const nalloc_size_class_record *record) {
  return (uint16_t)((uint16_t)record->slab_pages *
                    (uint16_t)NALLOC_SMALL_SLABS_REFILL_POLL_SLABS);
}

static inline bool
nalloc_small_slabs_reuse_queue_is_empty(const nalloc_small_slabs *slabs,
                                        nalloc_class_id size_class) {
  return !nalloc_page_id_is_valid(slabs->reuse_tail[size_class.value]);
}

static inline bool
nalloc_small_slabs_has_shared(const nalloc_small_slabs *slabs) {
  return slabs->shared_slab_count != 0U;
}

bool nalloc_small_slabs_initialize(nalloc_small_slabs *slabs);
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_slabs_is_canonical(const nalloc_small_slabs *slabs,
                                const nalloc_geometry_layout *layout);

static inline nalloc_page_id
nalloc_small_slabs_page(const nalloc_small_slabs *slabs,
                        nalloc_class_id size_class) {
  const nalloc_slab_ref slab = slabs->slab[size_class.value];
  return nalloc_slab_ref_is_exhausted(slab) ? nalloc_page_id_invalid()
                                            : nalloc_slab_ref_page(slab);
}

static inline void nalloc_small_slabs_publish(nalloc_small_slabs *slabs,
                                              nalloc_class_id size_class,
                                              nalloc_page_id page) {
  slabs->slab[size_class.value] = nalloc_slab_ref_from_page(page);
}

/* Common allocation attempt. The caller has validated the slabs, class, and
 * descriptor ownership. A missing or exhausted slab returns false
 * without changing output. */
static inline bool
nalloc_small_slabs_allocate(const nalloc_small_slabs *slabs,
                            const nalloc_geometry_layout *layout,
                            nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_slab_ref slab = slabs->slab[size_class.value];
  if (nalloc_slab_ref_is_exhausted(slab)) {
    return false;
  }
  return nalloc_small_slab_allocate_local(layout, size_class,
                                          nalloc_slab_ref_page(slab), address);
}

/* Leaf-only public fast attempt. Cached-slot exhaustion is a transition
 * just like an exhausted slab reference: no helper is called from here. */
static inline bool nalloc_small_slabs_allocate_cached(
    const nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, uintptr_t *address) {
  const nalloc_slab_ref slab = slabs->slab[size_class.value];
  if (nalloc_slab_ref_is_exhausted(slab)) {
    return false;
  }
  return nalloc_small_slab_allocate_cached(layout, size_class,
                                           nalloc_slab_ref_page(slab), address);
}

static inline void nalloc_small_slabs_note_return(nalloc_small_slabs *slabs,
                                                  nalloc_class_id size_class,
                                                  nalloc_page_id anchor) {
  if (nalloc_slab_ref_matches_page(slabs->slab[size_class.value], anchor)) {
    return;
  }
  slabs->policy_word |= UINT64_C(1) << size_class.value;
}

/* `slab[class]` is the owner-local return ticket published by refill.
 * A match proves stable owner, class, anchor, and local-record routing for this
 * epoch. Its return therefore mutates only the local bitmap; it need not
 * inspect prior fullness or reuse policy. A mismatch changes nothing and
 * requires general owner/remote routing. */
static inline bool nalloc_small_slabs_return_slab(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  if (!nalloc_slab_ref_matches_page(slabs->slab[size_class.value], anchor)) {
    return false;
  }
  nalloc_small_slab_return_local(layout, size_class, anchor, address);
  return true;
}

/* The caller established that this owner-local slab is in the reuse queue.
 * The preceding slab transition already queued it, so a return only requests
 * density reorder. */
static inline void nalloc_small_slabs_return_queued(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  nalloc_small_slab_return_local(layout, size_class, anchor, address);
  slabs->policy_word |= UINT64_C(1) << size_class.value;
}

/* Common same-owner return after descriptor routing established the exact
 * class, anchor, and object start. */
static inline void nalloc_small_slabs_return_local(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id anchor, uintptr_t address) {
  if (!nalloc_small_slabs_return_slab(slabs, layout, size_class, anchor,
                                      address)) {
    nalloc_small_slabs_return_queued(slabs, layout, size_class, anchor,
                                     address);
  }
}

/* Test/untrusted allocation boundary in a separate archive object. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_try_allocate(
    const nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, nalloc_class_id size_class, uintptr_t *address);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_try_return_local(
    nalloc_small_slabs *slabs, const nalloc_geometry_layout *layout,
    nalloc_owner_token owner, uintptr_t address);

/* Diagnostic/test oracle in its own archive object; production slab policy
 * does not reference or link it. Scans at most eight owner-local chunks and
 * returns the densest dense and sparse partial slabs plus the first empty slab.
 * Output remains unchanged on corruption. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_density_scan(
    const nalloc_page_arena *arena, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, nalloc_page_id excluded,
    const nalloc_small_slab_density_policy *policy,
    nalloc_small_slabs_density *density);

/* The caller established the owner slabs, arena, class, and geometry epoch.
 * Owner-only metadata polling visits the exact reuse queue for one class,
 * acquire-drains pending slab returns, and advances `remote_poll_page` after
 * every visit. Its storage in `slab[class]` external padding is an
 * implementation detail. It examines at most
 * page_budget governed payload pages and stops after one complete queue cycle.
 * Density selection remains a later policy operation and cannot restart
 * discovery. Remote free remains one RMW. Successful drains before a later
 * corrupt node are conservative and are not rolled back. */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_poll_remote(
    nalloc_small_slabs *slabs, const nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    uint16_t page_budget);

/* Reuses a valid non-full slab. Owner-local transitions maintain a complete
 * compact-ID reuse queue; refill density-sorts that queue when
 * needed and consumes ordered heads in O(1). Otherwise it creates a slab from
 * the populated owner arena and publishes only after first allocation. */
/* Fully validating refill adapter in the same separate archive object. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_slab_result
nalloc_small_slabs_allocate_slow(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address);
/* Refill after the registered owner, class, slabs, arena, and policy were
 * validated by the allocation dispatcher. */
NALLOC_NOINLINE nalloc_small_slab_result nalloc_small_slabs_allocate_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, const nalloc_vm_backend *backend,
    nalloc_class_id size_class, uint8_t start_entry,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address);
/* Reuse and remote-drain portion of refill, without acquiring payload pages.
 * NO_CAPACITY transfers the owner to its configured page provider. */
NALLOC_NOINLINE nalloc_small_slab_result nalloc_small_slabs_reuse_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address);
/* The caller's bitmap transition proved that the published class slab has no
 * owner-local slot. Reuse therefore starts at the density-ordered queue rather
 * than probing the same slab again. */
NALLOC_NOINLINE nalloc_small_slab_result
nalloc_small_slabs_exhausted_transition(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    const nalloc_small_slab_density_policy *policy, uintptr_t *address);
/* Completes a refill after another owner-local page provider published an
 * empty replacement slab. Queue mutation is identical to ordinary-arena
 * creation and remains outside the allocation hit. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_slab_result
nalloc_small_slabs_install_created(nalloc_small_slabs *slabs,
                                   nalloc_page_arena *arena,
                                   const nalloc_geometry_layout *layout,
                                   nalloc_class_id size_class,
                                   nalloc_page_id replacement,
                                   uintptr_t *address);

/* Retires only the selected empty slab. Cold retirement unlinks an arbitrary
 * queued slab directly, preserving the complete queue without reconstruction.
 */
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_retire_empty(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class);
NALLOC_NOINLINE NALLOC_COLD bool nalloc_small_slabs_retire_known_empty(
    nalloc_small_slabs *slabs, nalloc_page_arena *arena,
    const nalloc_geometry_layout *layout, nalloc_class_id size_class,
    nalloc_page_id anchor);

/* Trusted owner refill boundary. The caller established this owner epoch.
 * Inspect at most one current slab per class, release the first proved-empty
 * slab to the ordinary page bitmap, and stop. This does not walk reuse queues
 * or perform VM work. OK means one slab was released; NO_CAPACITY means none
 * was empty; QUARANTINED means published metadata was inconsistent. */
NALLOC_NOINLINE NALLOC_COLD nalloc_small_slab_outcome
nalloc_small_slabs_release_one_empty(nalloc_small_slabs *slabs,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout);

/* One owner-exclusive cold pass drains each inspected slab's isolated remote
 * bitmap. It retires a consecutive empty current/queue-head chain in linear
 * time. After reaching a live current slab, it scans that class queue once and
 * retires at most one empty interior slab. Completed exact retirements remain
 * committed if later metadata is corrupt. Live slab order is unchanged. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_slabs_retire_empty_pass(nalloc_small_slabs *slabs,
                                     nalloc_page_arena *arena,
                                     const nalloc_geometry_layout *layout);

/* Owner-exclusive close check. Drains remote words and inspects the complete
 * current/queued slab set without changing thread state or queue links. */
NALLOC_NOINLINE NALLOC_COLD bool
nalloc_small_slabs_check_live(nalloc_small_slabs *slabs,
                              nalloc_page_arena *arena,
                              const nalloc_geometry_layout *layout, bool *live);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
