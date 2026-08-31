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
  nalloc_small_slab_return_lane return_lane;
} nalloc_preload_thread_context;

typedef struct {
  NALLOC_ALIGNAS(64) _Atomic unsigned int claimed;
  nalloc_large_retention_cursor shared_cursor;
  unsigned char cursor_initialized;
  unsigned char padding[55];
} nalloc_preload_purge_control;

_Static_assert(sizeof(unsigned int) == sizeof(uint32_t),
               "preload state requires a 32-bit lock-free unsigned int");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2,
               "preload publication must always be lock-free");
_Static_assert(sizeof(nalloc_preload_atomic_line) == NALLOC_CACHE_LINE_BYTES,
               "shared preload words remain isolated cache lines");
_Static_assert(_Alignof(nalloc_preload_atomic_line) == NALLOC_CACHE_LINE_BYTES,
               "shared preload words remain cache-line aligned");
_Static_assert(offsetof(nalloc_preload_thread_context, thread) == 0U,
               "preload state preserves the small-thread base");
_Static_assert(sizeof(nalloc_preload_thread_context) == 472U,
               "preload adds one 24-byte return lane to compact thread state");
_Static_assert(sizeof(nalloc_preload_purge_control) == NALLOC_CACHE_LINE_BYTES,
               "manual purge control remains one isolated cache line");
_Static_assert(_Alignof(nalloc_preload_purge_control) ==
                   NALLOC_CACHE_LINE_BYTES,
               "manual purge claim remains cache-line aligned");

static nalloc_process_runtime nalloc_preload_runtime;
static nalloc_preload_atomic_line nalloc_preload_process_state;
static nalloc_preload_atomic_line nalloc_preload_slot_hint;
static nalloc_preload_purge_control nalloc_preload_purge;
static _Thread_local NALLOC_PRELOAD_TLS nalloc_preload_thread_context
    nalloc_tls;

static const nalloc_node_reclamation_policy nalloc_preload_purge_policy = {
    0U,
    {0U, NALLOC_RETENTION_OWNER_PAGE_CAPACITY, 1U,
     NALLOC_PAGE_ARENA_CHUNK_CAPACITY, 0U},
    {NALLOC_LARGE_RETENTION_PAGE_CAPACITY, UINT16_MAX, UINT8_MAX, 0U},
};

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
    nalloc_small_slab_return_lane_initialize(&nalloc_tls.return_lane);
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
  // allocator's unsigned address domain before validating geometry arithmetic.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const uintptr_t address = (uintptr_t)pointer;
  // NOLINTEND(performance-no-int-to-ptr)
  return nalloc_geometry_try_page_id(&runtime->layout.geometry, address, page);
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
  nalloc_small_slab_return_lane *const lane = &nalloc_tls.return_lane;
  if (nalloc_small_slab_return_lane_contains(lane, address)) {
    return;
  }
  const nalloc_page_id slab =
      nalloc_small_slabs_page(&thread->small, size_class);
  if (!nalloc_page_id_is_valid(slab)) {
    return;
  }
  nalloc_small_slab_return_lane_bind(lane, layout, size_class, slab);
}

static void nalloc_preload_prepare_return_address(nalloc_thread *thread,
                                                  uintptr_t address) {
  const nalloc_geometry_layout *const layout = &nalloc_preload_runtime.layout;
  const nalloc_page_id page =
      nalloc_geometry_page_id(&layout->geometry, address);
  const uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout->geometry, page);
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

NALLOC_NOINLINE static void
nalloc_preload_deallocate_page(nalloc_thread *thread, uintptr_t address,
                               nalloc_page_id page) {
  if (nalloc_allocation_try_deallocate_slab_page(
          &nalloc_preload_runtime.allocation, thread, address, page)) {
    return;
  }
  (void)nalloc_allocation_deallocate_page(&nalloc_preload_runtime.allocation,
                                          thread, address, page);
}

NALLOC_NOINLINE static void *
nalloc_preload_allocate_transition(size_t size, nalloc_class_id size_class) {
  nalloc_thread *thread = &nalloc_tls.thread;
  uintptr_t address = 0U;
  const nalloc_slab_ref slab = thread->small.slab[size_class.value];
  if (!nalloc_slab_ref_is_exhausted(slab)) {
    const nalloc_page_id anchor = nalloc_slab_ref_page(slab);
    if (nalloc_small_slab_allocate_transition(&nalloc_preload_runtime.layout,
                                              size_class, anchor, &address)) {
      // The slab and return lane remain published for this owner epoch.
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      return (void *)address;
    }
    if (nalloc_small_slab_allocate_remote_returned(
            &nalloc_preload_runtime.layout, size_class, anchor, &address)) {
      // Remote acquire made an exact slab slot owner-local again.
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      return (void *)address;
    }
  }

  if (thread->state != NALLOC_THREAD_REGISTERED) {
    thread = nalloc_current_thread_slow();
    if (thread == NULL) {
      errno = ENOMEM;
      return NULL;
    }
  }
  const size_t effective_size = size == 0U ? 1U : size;
  nalloc_allocation_route route;
  if (size_class.value < NALLOC_SIZE_CLASS_COUNT) {
    route = nalloc_allocation_policy_route_small(size_class);
  } else {
    if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES) {
      errno = ENOMEM;
      return NULL;
    }
    const uint32_t page_count =
        (uint32_t)(((effective_size - 1U) >>
                    NALLOC_ALLOCATION_POLICY_PAGE_SHIFT) +
                   1U);
    route = nalloc_allocation_policy_route_pages(
        page_count, NALLOC_ALLOCATION_POLICY_DEFAULT_MEDIUM_MAX_BYTES /
                        NALLOC_ALLOCATION_POLICY_PAGE_BYTES);
  }
  const nalloc_allocation_result result = nalloc_allocation_allocate_slow(
      &nalloc_preload_runtime.allocation, thread, route, effective_size,
      NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    errno = ENOMEM;
    return NULL;
  }
  if (size_class.value < NALLOC_SIZE_CLASS_COUNT) {
    nalloc_preload_prepare_return_lane(thread, &nalloc_preload_runtime.layout,
                                       route.size_class, address);
  }
  // Successful publication returns an exact payload base.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
}

NALLOC_NOINLINE static void
nalloc_preload_deallocate_transition(uintptr_t address) {
  nalloc_process_runtime *const runtime = nalloc_preload_ready_process();
  nalloc_page_id page = nalloc_page_id_invalid();
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  if (!nalloc_preload_pointer_owned_by(runtime, (void *)address, &page)) {
    return;
  }
  nalloc_thread *const thread = nalloc_current_thread();
  if (thread == NULL) {
    return;
  }
  // Ownership validation above establishes the fixed-window precondition. The
  // C free contract supplies an exact live allocation base.
  nalloc_preload_deallocate_page(thread, address, page);
}

static void nalloc_preload_deallocate(void *pointer) {
  if (pointer == NULL) {
    return;
  }
  nalloc_thread *const thread = &nalloc_tls.thread;
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const uintptr_t address = (uintptr_t)pointer;
  // NOLINTEND(performance-no-int-to-ptr)
  if (NALLOC_LIKELY(nalloc_small_slab_return_lane_try(&nalloc_tls.return_lane,
                                                      address))) {
    return;
  }
  if (NALLOC_LIKELY(thread->state == NALLOC_THREAD_REGISTERED)) {
    const nalloc_page_id page = nalloc_geometry_page_id(
        &nalloc_preload_runtime.layout.geometry, address);
    nalloc_preload_deallocate_page(thread, address, page);
    return;
  }
  nalloc_preload_deallocate_transition(address);
}

NALLOC_API void *nalloc_malloc(size_t size) {
  nalloc_thread *const thread = &nalloc_tls.thread;
  const nalloc_class_id size_class = nalloc_size_class_map_or_sentinel(size);
  uintptr_t address = 0U;
  if (NALLOC_LIKELY(nalloc_small_allocate_class(
          thread, &nalloc_preload_runtime.layout, size_class, &address))) {
    // Slab publication proves this exact payload base.
    // NOLINTBEGIN(performance-no-int-to-ptr)
    return (void *)address;
    // NOLINTEND(performance-no-int-to-ptr)
  }
  if (size_class.value == NALLOC_SIZE_CLASS_COUNT &&
      size <= NALLOC_LARGE_ZONE_MAX_BYTES) {
    const uint32_t page_count =
        (uint32_t)(((size - 1U) >> NALLOC_ALLOCATION_POLICY_PAGE_SHIFT) + 1U);
    if (nalloc_large_allocate_active(
            &nalloc_preload_runtime.large, &thread->large_active, page_count,
            size, NALLOC_SIZE_CLASS_MIN_ALIGNMENT, &address)) {
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      return (void *)address;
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
  const nalloc_allocation_result result = nalloc_allocation_calloc(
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
  const nalloc_allocation_result result = nalloc_allocation_reallocate(
      &nalloc_preload_runtime.allocation, thread, old_address, size, &address);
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

/* The public ABI established its alignment rules. This shared boundary owns
 * zero normalization, production bounds, registration, allocation, and return
 * routing without repeating those API checks. Zero reports the only remaining
 * public failure, ENOMEM; allocator payload addresses are always nonzero. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
NALLOC_NOINLINE static uintptr_t nalloc_api_allocate_aligned(size_t alignment,
                                                             size_t size) {
  const size_t effective_size = size == 0U ? 1U : size;
  if (effective_size > NALLOC_LARGE_ZONE_MAX_BYTES ||
      alignment > NALLOC_LARGE_ZONE_MAX_BYTES) {
    return 0U;
  }
  nalloc_thread *const thread = nalloc_current_thread();
  if (thread == NULL) {
    return 0U;
  }
  uintptr_t address = 0U;
  const nalloc_allocation_result result = nalloc_allocation_allocate_registered(
      &nalloc_preload_runtime.allocation, thread, effective_size, alignment,
      &address);
  if (result.outcome != NALLOC_DISPATCH_OK) {
    return 0U;
  }
  nalloc_preload_prepare_return_address(thread, address);
  return address;
}

NALLOC_API void *nalloc_aligned_alloc(size_t alignment, size_t size) {
  if (!nalloc_size_is_power_of_two(alignment) ||
      (size & (alignment - 1U)) != 0U) {
    errno = EINVAL;
    return NULL;
  }
  const uintptr_t address = nalloc_api_allocate_aligned(alignment, size);
  if (address == 0U) {
    errno = ENOMEM;
    return NULL;
  }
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
  const uintptr_t address = nalloc_api_allocate_aligned(alignment, size);
  if (address == 0U) {
    return ENOMEM;
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *output = (void *)address;
  // NOLINTEND(performance-no-int-to-ptr)
  return 0;
}

/* The public boundary owns the non-waiting claim. Keeping this stack-heavy
 * transition out of line leaves unavailable and contended calls frame-free. */
NALLOC_NOINLINE NALLOC_COLD static int
nalloc_preload_purge_step(nalloc_process_runtime *runtime) {
  if (nalloc_preload_purge.cursor_initialized == 0U) {
    if (!nalloc_large_retention_cursor_initialize(
            &runtime->large, &nalloc_preload_purge.shared_cursor)) {
      return NALLOC_PURGE_FAILED;
    }
    nalloc_preload_purge.cursor_initialized = 1U;
  }

  nalloc_owner_retention
      owner_observations[NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX];
  nalloc_retention_policy owner_policies[NALLOC_OWNER_REGISTRY_SLOT_COUNT_MAX];
  nalloc_node_reclamation_report report;
  const nalloc_node_maintenance_status status = nalloc_process_reclamation_step(
      runtime, &nalloc_preload_purge_policy, owner_observations, owner_policies,
      &nalloc_preload_purge.shared_cursor, &report);
  if (status != NALLOC_NODE_MAINTENANCE_READY) {
    return status == NALLOC_NODE_MAINTENANCE_NO_REQUEST ? NALLOC_PURGE_PENDING
                                                        : NALLOC_PURGE_FAILED;
  }

  if (report.request_kind != NALLOC_NODE_MAINTENANCE_REQUEST_NONE &&
      nalloc_tls.thread.state == NALLOC_THREAD_REGISTERED) {
    (void)nalloc_allocation_owner_maintenance(&runtime->allocation,
                                              &nalloc_tls.thread, NULL);
  }
  return report.request_kind == NALLOC_NODE_MAINTENANCE_REQUEST_NONE
             ? NALLOC_PURGE_COMPLETE
             : NALLOC_PURGE_PENDING;
}

NALLOC_API int nalloc_purge(void) {
  nalloc_process_runtime *const runtime = nalloc_preload_ready_process();
  if (runtime == NULL) {
    return NALLOC_PURGE_UNAVAILABLE;
  }
  unsigned int expected = 0U;
  if (!atomic_compare_exchange_strong_explicit(
          &nalloc_preload_purge.claimed, &expected, 1U, memory_order_acquire,
          memory_order_relaxed)) {
    return NALLOC_PURGE_BUSY;
  }
  const int status = nalloc_preload_purge_step(runtime);
  atomic_store_explicit(&nalloc_preload_purge.claimed, 0U,
                        memory_order_release);
  return status;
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
