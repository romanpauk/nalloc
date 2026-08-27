#include "nalloc/nalloc.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

#include "nalloc/internal/process_runtime.h"

#if !defined(__linux__)
#error "The initial nalloc preload adapter is Linux-only"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NALLOC_PRELOAD_TLS __attribute__((tls_model("initial-exec")))
#else
#define NALLOC_PRELOAD_TLS
#endif

typedef uint32_t nalloc_preload_state;

#define NALLOC_PRELOAD_EMPTY UINT32_C(0)
#define NALLOC_PRELOAD_INITIALIZING UINT32_C(1)
#define NALLOC_PRELOAD_READY UINT32_C(2)
#define NALLOC_PRELOAD_FAILED UINT32_C(3)

typedef struct {
  NALLOC_ALIGNAS(64) _Atomic unsigned int value;
  unsigned char padding[60];
} nalloc_preload_atomic_line;

typedef struct {
  nalloc_thread thread;
  nalloc_slab_return_lane return_lane;
} nalloc_preload_thread_context;

_Static_assert(sizeof(unsigned int) == sizeof(uint32_t),
               "preload state requires a 32-bit lock-free unsigned int");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2,
               "preload publication must always be lock-free");
_Static_assert(sizeof(nalloc_preload_atomic_line) == NALLOC_CACHE_LINE_BYTES,
               "shared preload words remain isolated cache lines");
_Static_assert(_Alignof(nalloc_preload_atomic_line) == NALLOC_CACHE_LINE_BYTES,
               "shared preload words remain cache-line aligned");
_Static_assert(offsetof(nalloc_preload_thread_context, thread) == 0U,
               "prepared preload state preserves the small-thread base");
_Static_assert(sizeof(nalloc_preload_thread_context) == 480U,
               "preload adds one 24-byte return lane to compact thread state");

static nalloc_process_runtime nalloc_preload_runtime;
static nalloc_preload_atomic_line nalloc_preload_process_state;
static nalloc_preload_atomic_line nalloc_preload_slot_hint;
static _Thread_local NALLOC_PRELOAD_TLS nalloc_preload_thread_context
    nalloc_tls;

static nalloc_process_runtime *nalloc_preload_process(void) {
  nalloc_preload_state state = (nalloc_preload_state)atomic_load_explicit(
      &nalloc_preload_process_state.value, memory_order_acquire);
  if (state == NALLOC_PRELOAD_READY) {
    return &nalloc_preload_runtime;
  }
  if (state != NALLOC_PRELOAD_EMPTY) {
    return NULL;
  }

  unsigned int expected = NALLOC_PRELOAD_EMPTY;
  if (!atomic_compare_exchange_strong_explicit(
          &nalloc_preload_process_state.value, &expected,
          NALLOC_PRELOAD_INITIALIZING, memory_order_acq_rel,
          memory_order_acquire)) {
    return expected == NALLOC_PRELOAD_READY ? &nalloc_preload_runtime : NULL;
  }

  const nalloc_process_result result = nalloc_process_runtime_bootstrap(
      nalloc_vm_platform_backend(), NALLOC_GEOMETRY_G1,
      &nalloc_preload_runtime);
  const unsigned int published =
      result.outcome == NALLOC_PROCESS_BOOTSTRAP_READY ? NALLOC_PRELOAD_READY
                                                       : NALLOC_PRELOAD_FAILED;
  atomic_store_explicit(&nalloc_preload_process_state.value, published,
                        memory_order_release);
  return published == NALLOC_PRELOAD_READY ? &nalloc_preload_runtime : NULL;
}

NALLOC_NOINLINE static nalloc_thread *nalloc_current_thread_slow(void) {
  nalloc_thread *const thread = &nalloc_tls.thread;
  if (thread->state == NALLOC_THREAD_REGISTERED) {
    return thread;
  }
  if (thread->state == NALLOC_THREAD_UNINITIALIZED) {
    if (!nalloc_thread_initialize(thread)) {
      return NULL;
    }
    nalloc_slab_return_lane_initialize(&nalloc_tls.return_lane);
  }
  if (thread->state != NALLOC_THREAD_INACTIVE) {
    return NULL;
  }

  nalloc_process_runtime *runtime = nalloc_preload_process();
  if (runtime == NULL) {
    return NULL;
  }
  const unsigned int hint = atomic_fetch_add_explicit(
      &nalloc_preload_slot_hint.value, 1U, memory_order_relaxed);
  const uint16_t start_slot =
      (uint16_t)(hint % NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX);
  if (nalloc_thread_register(&runtime->small, start_slot, thread).outcome !=
      NALLOC_SMALL_OK) {
    return NULL;
  }
  return thread;
}

static inline nalloc_thread *nalloc_current_thread(void) {
  nalloc_thread *const thread = &nalloc_tls.thread;
  return thread->state == NALLOC_THREAD_REGISTERED
             ? thread
             : nalloc_current_thread_slow();
}

static bool
nalloc_preload_pointer_owned_by(const nalloc_process_runtime *runtime,
                                const void *pointer, nalloc_page_id *page) {
  if (runtime == NULL || pointer == NULL || page == NULL) {
    return false;
  }
  // The public pointer boundary intentionally converts representation to the
  // allocator's unsigned address domain before checked geometry arithmetic.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const uintptr_t address = (uintptr_t)pointer;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_geometry_page_id_checked(&runtime->layout.geometry, address,
                                         page);
}

static nalloc_process_runtime *nalloc_preload_ready_process(void) {
  return atomic_load_explicit(&nalloc_preload_process_state.value,
                              memory_order_acquire) == NALLOC_PRELOAD_READY
             ? &nalloc_preload_runtime
             : NULL;
}

static void nalloc_preload_prepare_return_lane(
    nalloc_thread *thread, const nalloc_geometry_layout *layout,
    nalloc_class_id size_class, uintptr_t address) {
  nalloc_slab_return_lane *const lane = &nalloc_tls.return_lane;
  if (nalloc_slab_return_lane_contains(lane, address)) {
    return;
  }
  const nalloc_page_id active =
      nalloc_active_slab_page_unchecked(&thread->active, size_class);
  if (!nalloc_page_id_is_valid(active)) {
    return;
  }
  nalloc_slab_return_lane_prepare_unchecked(lane, layout, size_class, active);
}

static void nalloc_preload_prepare_return_address(nalloc_thread *thread,
                                                  uintptr_t address) {
  const nalloc_geometry_layout *const layout = &nalloc_preload_runtime.layout;
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout->geometry, page);
  // Successful allocation publication proves this external page accessible.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *(const nalloc_page_descriptor *)descriptor_address;
  // NOLINTEND(performance-no-int-to-ptr)
  if (nalloc_page_descriptor_kind(descriptor) != NALLOC_PAGE_KIND_SLAB) {
    return;
  }
  nalloc_preload_prepare_return_lane(
      thread, layout, nalloc_page_descriptor_slab_class(descriptor), address);
}

NALLOC_NOINLINE static void nalloc_preload_deallocate_page_unchecked(
    nalloc_thread *thread, uintptr_t address, nalloc_page_id page) {
  if (nalloc_allocation_try_deallocate_slab_page_unchecked(
          &nalloc_preload_runtime.allocation, thread, address, page)) {
    return;
  }
  (void)nalloc_allocation_deallocate_page_unchecked(
      &nalloc_preload_runtime.allocation, thread, address, page);
}

NALLOC_NOINLINE static void *
nalloc_preload_allocate_general_transition(size_t size) {
  nalloc_thread *thread = nalloc_current_thread();
  if (thread == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  const size_t effective_size = size == 0U ? 1U : size;
  const nalloc_allocation_route route =
      nalloc_allocation_policy_route_unchecked(
          nalloc_preload_runtime.allocation.policy, effective_size,
          NALLOC_SIZE_CLASS_MIN_ALIGNMENT);
  uintptr_t address = 0U;
  const nalloc_allocation_result result =
      nalloc_allocation_allocate_route_unchecked(
          &nalloc_preload_runtime.allocation, thread, route, effective_size,
          NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    errno = ENOMEM;
    return NULL;
  }
  if (route.regime == NALLOC_ALLOCATION_SMALL) {
    nalloc_preload_prepare_return_lane(thread, &nalloc_preload_runtime.layout,
                                       route.size_class, address);
  }
  // Successful publication returns an exact payload base.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
}

NALLOC_NOINLINE static void *
nalloc_preload_allocate_transition(size_t size, nalloc_class_id size_class) {
  nalloc_thread *const thread = &nalloc_tls.thread;
  uintptr_t address = 0U;
  const nalloc_active_ref active = thread->active.by_class[size_class.value];
  if (!nalloc_active_ref_is_exhausted(active)) {
    const nalloc_page_id anchor = nalloc_active_ref_page_unchecked(active);
    nalloc_local_bitmap *const local = nalloc_slab_local_record_unchecked(
        &nalloc_preload_runtime.layout, anchor);
    if (local->nonempty_word_mask != 0U) {
      if (!nalloc_slab_allocate_local_transition_unchecked(
              &nalloc_preload_runtime.layout, size_class, anchor, &address)) {
        return nalloc_preload_allocate_general_transition(size);
      }
      // The active slab and return lane remain published for this owner epoch.
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      return (void *)address;
    }
  }
  if (!nalloc_active_ref_is_exhausted(active) ||
      (size_class.value < NALLOC_SIZE_CLASS_COUNT &&
       thread->state == NALLOC_THREAD_REGISTERED)) {
    const nalloc_small_result result =
        nalloc_small_allocate_refill_class_unchecked(
            &nalloc_preload_runtime.small, thread, size_class, &address);
    if (result.outcome != NALLOC_SMALL_OK) {
      errno = ENOMEM;
      return NULL;
    }
    nalloc_preload_prepare_return_lane(thread, &nalloc_preload_runtime.layout,
                                       size_class, address);
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return (void *)address;
  }
  return nalloc_preload_allocate_general_transition(size);
}

NALLOC_NOINLINE static void
nalloc_preload_deallocate_transition(nalloc_thread *thread, uintptr_t address) {
  if (thread->state == NALLOC_THREAD_REGISTERED) {
    const nalloc_page_id page = nalloc_geometry_page_id_unchecked(
        &nalloc_preload_runtime.layout.geometry, address);
    nalloc_preload_deallocate_page_unchecked(thread, address, page);
    return;
  }
  nalloc_process_runtime *const runtime = nalloc_preload_ready_process();
  nalloc_page_id page = nalloc_page_id_invalid();
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  if (!nalloc_preload_pointer_owned_by(runtime, (void *)address, &page)) {
    return;
  }
  thread = nalloc_current_thread();
  if (thread == NULL) {
    return;
  }
  // Ownership validation above establishes the fixed-window precondition. The
  // C free contract supplies an exact live allocation base.
  nalloc_preload_deallocate_page_unchecked(thread, address, page);
}

static void nalloc_preload_deallocate(void *pointer) {
  if (pointer == NULL) {
    return;
  }
  nalloc_thread *const thread = &nalloc_tls.thread;
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const uintptr_t address = (uintptr_t)pointer;
  // NOLINTEND(performance-no-int-to-ptr)
  if (NALLOC_LIKELY(nalloc_slab_return_lane_try_unchecked(
          &nalloc_tls.return_lane, address))) {
    return;
  }
  nalloc_preload_deallocate_transition(thread, address);
}

NALLOC_API void *nalloc_malloc(size_t size) {
  nalloc_thread *const thread = &nalloc_tls.thread;
  const size_t effective_size = size == 0U ? 1U : size;
  const nalloc_class_id size_class =
      nalloc_size_class_map_or_sentinel(effective_size);
  uintptr_t address = 0U;
  if (NALLOC_LIKELY(nalloc_small_allocate_class_unchecked(
          thread, &nalloc_preload_runtime.layout, size_class, &address))) {
    // Active-slab publication proves this exact payload base.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    return (void *)address;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  if (size_class.value == NALLOC_SIZE_CLASS_COUNT) {
    if (effective_size <= NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES) {
      const size_t page_count =
          ((effective_size - 1U) >> NALLOC_ALLOCATION_POLICY_PAGE_SHIFT) + 1U;
      if (nalloc_medium_allocate_prepared_unchecked(
              &nalloc_preload_runtime.medium, &thread->medium_active,
              (uint16_t)page_count, effective_size, &address)) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        return (void *)address;
      }
    } else if (effective_size <= NALLOC_LARGE_ZONE_MAX_BYTES) {
      const uint32_t page_count =
          (uint32_t)(((effective_size - 1U) >>
                      NALLOC_ALLOCATION_POLICY_PAGE_SHIFT) +
                     1U);
      if (nalloc_large_run_allocate_prepared_unchecked(
              &nalloc_preload_runtime.large, &thread->large_active, page_count,
              effective_size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &address)) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        return (void *)address;
      }
    }
  }
  return nalloc_preload_allocate_transition(size, size_class);
}

NALLOC_API void *nalloc_calloc(size_t count, size_t size) {
  nalloc_thread *thread = nalloc_current_thread();
  if (thread == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  uintptr_t address = 0U;
  const nalloc_allocation_result result = nalloc_allocation_calloc_unchecked(
      &nalloc_preload_runtime.allocation, thread, count, size, &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    errno = ENOMEM;
    return NULL;
  }
  nalloc_preload_prepare_return_address(thread, address);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
}

NALLOC_API void *nalloc_realloc(void *pointer, size_t size) {
  if (pointer != NULL) {
    nalloc_process_runtime *runtime = &nalloc_preload_runtime;
    if (nalloc_tls.thread.state != NALLOC_THREAD_REGISTERED) {
      runtime = nalloc_preload_ready_process();
    }
    nalloc_page_id page = nalloc_page_id_invalid();
    if (!nalloc_preload_pointer_owned_by(runtime, pointer, &page)) {
      errno = ENOMEM;
      return NULL;
    }
  }
  nalloc_thread *thread = nalloc_current_thread();
  if (thread == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const uintptr_t old_address = (uintptr_t)pointer;
  // NOLINTEND(performance-no-int-to-ptr)
  uintptr_t address = 0U;
  const nalloc_allocation_result result =
      nalloc_allocation_reallocate_unchecked(&nalloc_preload_runtime.allocation,
                                             thread, old_address, size,
                                             &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    errno = ENOMEM;
    return NULL;
  }
  if (address != 0U) {
    nalloc_preload_prepare_return_address(thread, address);
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
}

NALLOC_API void nalloc_free(void *pointer) {
  nalloc_preload_deallocate(pointer);
}

NALLOC_API void *nalloc_aligned_alloc(size_t alignment, size_t size) {
  if (!nalloc_size_is_power_of_two(alignment) ||
      (size & (alignment - 1U)) != 0U) {
    errno = EINVAL;
    return NULL;
  }
  nalloc_thread *thread = nalloc_current_thread();
  if (thread == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  uintptr_t address = 0U;
  const nalloc_allocation_result result =
      nalloc_allocation_aligned_alloc_unchecked(
          &nalloc_preload_runtime.allocation, thread, alignment, size,
          &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    errno = ENOMEM;
    return NULL;
  }
  nalloc_preload_prepare_return_address(thread, address);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
}

NALLOC_API int nalloc_posix_memalign(void **output, size_t alignment,
                                     size_t size) {
  if (output == NULL || !nalloc_size_is_power_of_two(alignment) ||
      alignment % sizeof(void *) != 0U) {
    return EINVAL;
  }
  nalloc_thread *thread = nalloc_current_thread();
  if (thread == NULL) {
    return ENOMEM;
  }
  uintptr_t address = 0U;
  const nalloc_allocation_result result =
      nalloc_allocation_posix_memalign_unchecked(
          &nalloc_preload_runtime.allocation, thread, alignment, size,
          &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    return ENOMEM;
  }
  nalloc_preload_prepare_return_address(thread, address);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *output = (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return 0;
}

NALLOC_API int nalloc_pointer_is_owned(const void *pointer) {
  nalloc_page_id page = nalloc_page_id_invalid();
  return nalloc_preload_pointer_owned_by(nalloc_preload_ready_process(),
                                         pointer, &page)
             ? 1
             : 0;
}

/* Linux interposition names are exact aliases: one semantic implementation and
 * one hot instruction body serve prefixed and platform entry points. */
#if !defined(NALLOC_NO_INTERPOSE)
// Standard ABI signatures deliberately retain their specified argument order.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
NALLOC_API void *malloc(size_t size) __attribute__((alias("nalloc_malloc")));
NALLOC_API void *calloc(size_t count, size_t size)
    __attribute__((alias("nalloc_calloc")));
NALLOC_API void *realloc(void *pointer, size_t size)
    __attribute__((alias("nalloc_realloc")));
NALLOC_API void free(void *pointer) __attribute__((alias("nalloc_free")));
NALLOC_API void *aligned_alloc(size_t alignment, size_t size)
    __attribute__((alias("nalloc_aligned_alloc")));
NALLOC_API int posix_memalign(void **output, size_t alignment, size_t size)
    __attribute__((alias("nalloc_posix_memalign")));
// NOLINTEND(bugprone-easily-swappable-parameters)
#endif
