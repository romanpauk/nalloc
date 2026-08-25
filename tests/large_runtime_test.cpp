#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/large_descriptor.h"
#include "nalloc/internal/large_plane.h"
#include "nalloc/internal/large_runtime.h"

namespace {

struct RecordingBackend {
  const nalloc_vm_backend *inner{};
  std::uintptr_t payload_base{};
  std::uintptr_t payload_end{};
  std::atomic<std::size_t> payload_commit_calls{0U};
  std::atomic<std::size_t> advice_calls{0U};
  bool fail_payload_commit{};
  bool fail_all_commit{};
  bool fail_advice{};
  std::uintptr_t advised_address{};
  std::size_t advised_bytes{};
};

nalloc_vm_status recording_commit(void *raw, std::uintptr_t address,
                                  std::size_t bytes) {
  auto &recording = *static_cast<RecordingBackend *>(raw);
  if (recording.fail_all_commit) {
    return NALLOC_VM_SYSTEM_ERROR;
  }
  const bool payload =
      address >= recording.payload_base && address < recording.payload_end;
  if (payload) {
    recording.payload_commit_calls.fetch_add(1U, std::memory_order_relaxed);
    if (recording.fail_payload_commit) {
      return NALLOC_VM_OUT_OF_MEMORY;
    }
  }
  return recording.inner->commit(recording.inner->context, address, bytes);
}

// Callback shape is fixed by nalloc_vm_huge_page_fn.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status recording_advice(void *raw, std::uintptr_t address,
                                  std::size_t bytes,
                                  nalloc_vm_huge_page_mode mode) {
  auto &recording = *static_cast<RecordingBackend *>(raw);
  if (mode != NALLOC_VM_HUGE_PAGE_PREFER) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  recording.advice_calls.fetch_add(1U, std::memory_order_relaxed);
  recording.advised_address = address;
  recording.advised_bytes = bytes;
  return recording.fail_advice ? NALLOC_VM_SYSTEM_ERROR : NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

class LargeRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK ||
        nalloc_large_pool_bootstrap(backend_, &layout_, &pool_).outcome !=
            NALLOC_LARGE_POOL_BOOTSTRAP_READY) {
      return;
    }
    runtime_ = {&layout_, &pool_, backend_};
    ready_ = nalloc_large_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (nalloc_large_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_large_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap large runtime";
    }
  }

  nalloc_large_result allocate(std::size_t size, std::size_t alignment,
                               std::uintptr_t *address) {
    return nalloc_large_allocate(
        &runtime_, nalloc_owner_token_make(1U), nalloc_large_group_id_make(0U),
        nalloc_extent_id_make(0U), size, alignment, address);
  }

  nalloc_vm_backend recording_backend(RecordingBackend &recording) {
    nalloc_vm_backend wrapper = *backend_;
    wrapper.context = &recording;
    wrapper.commit = recording_commit;
    wrapper.advise_huge = recording_advice;
    return wrapper;
  }

  nalloc_page_id first_anchor(std::size_t size, std::size_t alignment) {
    nalloc_large_zone_id zone = nalloc_large_zone_id_invalid();
    EXPECT_TRUE(nalloc_large_zone_map_checked(size, alignment, &zone));
    nalloc_large_partition_group_config config{};
    EXPECT_TRUE(nalloc_large_partition_group_config_checked(
        layout_.geometry.profile, zone, nalloc_large_group_id_make(0U),
        &config));
    return nalloc_page_id_make(config.first_chunk.value
                               << NALLOC_CHUNK_PAGE_SHIFT);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_large_pool pool_{};
  nalloc_large_runtime runtime_{};
  bool ready_{};
};

TEST(LargeRuntime, FreezesCompactExplicitContext) {
  EXPECT_EQ(sizeof(nalloc_large_result), 2U);
  EXPECT_EQ(sizeof(nalloc_large_runtime), NALLOC_LARGE_RUNTIME_BYTES);
  EXPECT_EQ(sizeof(nalloc_large_runtime), sizeof(void *) * 3U);
  EXPECT_FALSE(nalloc_large_runtime_is_canonical(nullptr));
  const nalloc_large_runtime empty{};
  EXPECT_FALSE(nalloc_large_runtime_is_canonical(&empty));

  std::uintptr_t unchanged = std::uintptr_t{0x5151};
  EXPECT_EQ(nalloc_large_allocate(nullptr, nalloc_owner_token_make(1U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), 1U, 1U, &unchanged)
                .outcome,
            NALLOC_LARGE_INVALID);
  EXPECT_EQ(unchanged, std::uintptr_t{0x5151});
  EXPECT_EQ(nalloc_large_deallocate(nullptr, unchanged).outcome,
            NALLOC_LARGE_INVALID);
}

TEST_F(LargeRuntimePlatform, RejectsUnsupportedRequestsWithoutChangingOutput) {
  require_runtime();
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x5252};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(allocate(0U, layout_.page_size, &unchanged).outcome,
            NALLOC_LARGE_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(allocate(NALLOC_LARGE_ZONE_MAX_BYTES + std::size_t{1U},
                     layout_.page_size, &unchanged)
                .outcome,
            NALLOC_LARGE_UNSUPPORTED_SIZE);
  EXPECT_EQ(allocate(NALLOC_LARGE_ZONE_MIN_BYTES, 3U, &unchanged).outcome,
            NALLOC_LARGE_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
}

TEST_F(LargeRuntimePlatform,
       AllocatesFreesAndReusesRetainedPayloadWithoutBookkeepingAccess) {
  require_runtime();
  constexpr std::size_t requested = NALLOC_LARGE_ZONE_MIN_BYTES;
  std::uintptr_t address = 0U;
  ASSERT_EQ(allocate(requested, requested, &address).outcome, NALLOC_LARGE_OK);
  ASSERT_NE(address, 0U);
  EXPECT_EQ(address % requested, 0U);

  const nalloc_page_id anchor =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  nalloc_large_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_large_plane_resolve(&layout_, anchor, &head));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(head, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_LIVE);

  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, requested, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);
  EXPECT_EQ(nalloc_large_deallocate(&runtime_, address).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, requested,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);

  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime counted{&layout_, &pool_, &wrapper};
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_large_allocate(&counted, nalloc_owner_token_make(2U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), requested,
                                  requested, &reused)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(recording.payload_commit_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(nalloc_large_deallocate(&counted, reused).outcome, NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, RetainedPrefixCommitsOnlyTheGrowthSuffix) {
  require_runtime();
  constexpr std::size_t first_size = std::size_t{128U} * 1024U;
  constexpr std::size_t grown_size = NALLOC_LARGE_ZONE_MIN_BYTES;
  std::uintptr_t first = 0U;
  ASSERT_EQ(allocate(first_size, layout_.page_size, &first).outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_deallocate(&runtime_, first).outcome, NALLOC_LARGE_OK);

  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime counted{&layout_, &pool_, &wrapper};
  std::uintptr_t grown = 0U;
  ASSERT_EQ(nalloc_large_allocate(&counted, nalloc_owner_token_make(6U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), grown_size,
                                  layout_.page_size, &grown)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(grown, first);
  EXPECT_EQ(recording.payload_commit_calls.load(std::memory_order_relaxed), 1U);
  ASSERT_EQ(nalloc_large_deallocate(&counted, grown).outcome, NALLOC_LARGE_OK);

  recording.payload_commit_calls.store(0U, std::memory_order_relaxed);
  std::uintptr_t shrunk = 0U;
  ASSERT_EQ(nalloc_large_allocate(&counted, nalloc_owner_token_make(7U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), first_size,
                                  layout_.page_size, &shrunk)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(shrunk, first);
  EXPECT_EQ(recording.payload_commit_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(nalloc_large_deallocate(&counted, shrunk).outcome, NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, CrossThreadFreeDoesNotAccessProtectedPayload) {
  require_runtime();
  constexpr std::size_t requested = std::size_t{2U} * 1024U * 1024U;
  std::uintptr_t address = 0U;
  ASSERT_EQ(allocate(requested, requested, &address).outcome, NALLOC_LARGE_OK);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, address, requested, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);
  nalloc_large_result result{};
  std::thread freeing(
      [&] { result = nalloc_large_deallocate(&runtime_, address); });
  freeing.join();
  EXPECT_EQ(result.outcome, NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_vm_protect(backend_, address, requested,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
}

TEST_F(LargeRuntimePlatform,
       ConcurrentAllocationAndProtectedCrossThreadFreePreserveUniqueness) {
  require_runtime();
  constexpr std::size_t thread_count = 8U;
  constexpr std::size_t per_thread = 8U;
  constexpr std::size_t allocation_count = thread_count * per_thread;
  constexpr std::size_t requested = NALLOC_LARGE_ZONE_MIN_BYTES;
  std::array<std::uintptr_t, allocation_count> addresses{};
  std::atomic<std::size_t> failures{0U};
  std::array<std::thread, thread_count> threads;
  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      for (std::size_t local = 0U; local < per_thread; ++local) {
        const std::size_t index = thread * per_thread + local;
        constexpr std::size_t attempt_limit = 10000U;
        for (std::size_t attempt = 0U; attempt < attempt_limit; ++attempt) {
          const nalloc_large_result result = nalloc_large_allocate(
              &runtime_,
              nalloc_owner_token_make(static_cast<std::uint32_t>(thread + 1U)),
              nalloc_large_group_id_make(static_cast<std::uint16_t>(thread)),
              nalloc_extent_id_make(static_cast<std::uint16_t>(local)),
              requested, layout_.page_size, &addresses[index]);
          if (result.outcome == NALLOC_LARGE_OK) {
            break;
          }
          if (result.outcome != NALLOC_LARGE_UNAVAILABLE &&
              result.outcome != NALLOC_LARGE_RETRYABLE) {
            failures.fetch_add(1U, std::memory_order_relaxed);
            break;
          }
          std::this_thread::yield();
        }
        if (addresses[index] == 0U) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  ASSERT_EQ(failures.load(std::memory_order_relaxed), 0U);
  for (std::size_t left = 0U; left < addresses.size(); ++left) {
    ASSERT_NE(addresses[left], 0U);
    for (std::size_t right = left + 1U; right < addresses.size(); ++right) {
      ASSERT_NE(addresses[left], addresses[right]);
    }
    ASSERT_EQ(nalloc_vm_protect(backend_, addresses[left], requested,
                                NALLOC_VM_ACCESS_NONE),
              NALLOC_VM_OK);
  }

  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      for (std::size_t local = 0U; local < per_thread; ++local) {
        const std::size_t index = local * thread_count + thread;
        if (nalloc_large_deallocate(&runtime_, addresses[index]).outcome !=
            NALLOC_LARGE_OK) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }
  EXPECT_EQ(failures.load(std::memory_order_relaxed), 0U);
}

TEST_F(LargeRuntimePlatform, RejectsInteriorPointerWithoutMutatingLifetime) {
  require_runtime();
  constexpr std::size_t requested = NALLOC_LARGE_ZONE_MIN_BYTES;
  std::uintptr_t address = 0U;
  ASSERT_EQ(allocate(requested, layout_.page_size, &address).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(
      nalloc_large_deallocate(&runtime_, address + layout_.page_size).outcome,
      NALLOC_LARGE_INVALID);
  EXPECT_EQ(nalloc_large_deallocate(&runtime_, address).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(nalloc_large_deallocate(&runtime_, address).outcome,
            NALLOC_LARGE_INVALID);
}

TEST_F(LargeRuntimePlatform, PayloadCommitFailureQuarantinesExactExtent) {
  require_runtime();
  constexpr std::size_t requested = NALLOC_LARGE_ZONE_MIN_BYTES;
  const nalloc_page_id anchor = first_anchor(requested, layout_.page_size);
  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  recording.fail_payload_commit = true;
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime failing{&layout_, &pool_, &wrapper};
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x5353};
  std::uintptr_t unchanged = sentinel;
  const nalloc_large_result result = nalloc_large_allocate(
      &failing, nalloc_owner_token_make(3U), nalloc_large_group_id_make(0U),
      nalloc_extent_id_make(0U), requested, layout_.page_size, &unchanged);
  EXPECT_EQ(result.outcome, NALLOC_LARGE_FAILED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(recording.payload_commit_calls.load(std::memory_order_relaxed), 1U);

  nalloc_large_head_record *head = nullptr;
  ASSERT_TRUE(nalloc_large_plane_resolve(&layout_, anchor, &head));
  nalloc_large_head_snapshot snapshot{};
  ASSERT_TRUE(nalloc_large_head_snapshot_read(head, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_LARGE_HEAD_QUARANTINED);
  std::uintptr_t descriptor_address = 0U;
  ASSERT_TRUE(nalloc_geometry_descriptor_checked(&layout_.geometry, anchor,
                                                 &descriptor_address));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const auto descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_page_descriptor_kind(descriptor),
            NALLOC_PAGE_KIND_QUARANTINED);
}

TEST_F(LargeRuntimePlatform, MetadataCommitFailureNeverPublishesAnAddress) {
  require_runtime();
  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  recording.fail_all_commit = true;
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime failing{&layout_, &pool_, &wrapper};
  std::uintptr_t unchanged = std::uintptr_t{0x5454};
  const nalloc_large_result result = nalloc_large_allocate(
      &failing, nalloc_owner_token_make(4U), nalloc_large_group_id_make(0U),
      nalloc_extent_id_make(0U), NALLOC_LARGE_ZONE_MIN_BYTES, layout_.page_size,
      &unchanged);
  EXPECT_EQ(result.outcome, NALLOC_LARGE_QUARANTINED);
  EXPECT_EQ(result.operation_status, NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(unchanged, std::uintptr_t{0x5454});
  EXPECT_EQ(recording.payload_commit_calls.load(std::memory_order_relaxed), 0U);
}

TEST_F(LargeRuntimePlatform, AdvisesOnlyCompleteHugePayloadSubranges) {
  require_runtime();
  constexpr std::size_t huge = std::size_t{2U} * 1024U * 1024U;
  layout_.huge_page_size = huge;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime advised{&layout_, &pool_, &wrapper};
  std::uintptr_t address = 0U;
  ASSERT_EQ(nalloc_large_allocate(&advised, nalloc_owner_token_make(5U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U),
                                  huge + layout_.page_size, huge, &address)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(recording.advice_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(recording.advised_address, address);
  EXPECT_EQ(recording.advised_bytes, huge);
  EXPECT_EQ(nalloc_large_deallocate(&advised, address).outcome,
            NALLOC_LARGE_OK);
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_large_allocate(&advised, nalloc_owner_token_make(8U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U),
                                  huge + layout_.page_size, huge, &reused)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(recording.advice_calls.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(nalloc_large_deallocate(&advised, reused).outcome, NALLOC_LARGE_OK);
}

TEST_F(LargeRuntimePlatform, FailedHugeAdviceRetriesOnRetainedReuse) {
  require_runtime();
  constexpr std::size_t huge = std::size_t{2U} * 1024U * 1024U;
  layout_.huge_page_size = huge;
  layout_.vm_capabilities |=
      NALLOC_VM_CAP_HUGE_PAGE_QUERY | NALLOC_VM_CAP_HUGE_PAGE_ADVISE;
  RecordingBackend recording{backend_, layout_.geometry.user_base,
                             layout_.geometry.user_base +
                                 layout_.geometry.window_bytes};
  recording.fail_advice = true;
  nalloc_vm_backend wrapper = recording_backend(recording);
  nalloc_large_runtime advised{&layout_, &pool_, &wrapper};
  std::uintptr_t address = 0U;
  ASSERT_EQ(nalloc_large_allocate(&advised, nalloc_owner_token_make(9U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), huge, huge,
                                  &address)
                .outcome,
            NALLOC_LARGE_OK);
  ASSERT_EQ(nalloc_large_deallocate(&advised, address).outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(recording.advice_calls.load(std::memory_order_relaxed), 1U);

  recording.fail_advice = false;
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_large_allocate(&advised, nalloc_owner_token_make(10U),
                                  nalloc_large_group_id_make(0U),
                                  nalloc_extent_id_make(0U), huge, huge,
                                  &reused)
                .outcome,
            NALLOC_LARGE_OK);
  EXPECT_EQ(reused, address);
  EXPECT_EQ(recording.advice_calls.load(std::memory_order_relaxed), 2U);
  EXPECT_EQ(nalloc_large_deallocate(&advised, reused).outcome, NALLOC_LARGE_OK);
}

} // namespace
