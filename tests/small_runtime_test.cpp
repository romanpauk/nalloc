#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/registry_plane.h"
#include "nalloc/internal/small_runtime.h"

namespace {

constexpr std::uint32_t runtime_group_count = 2U;
constexpr std::uint16_t runtime_first_slot = 65U;
constexpr std::uint16_t runtime_slot_count = 8U;

void expect_thread_equal(const nalloc_thread &actual,
                         const nalloc_thread &expected) {
  for (std::size_t index = 0U; index < NALLOC_ACTIVE_SLAB_SLOT_COUNT; ++index) {
    EXPECT_EQ(actual.active.by_class[index].value,
              expected.active.by_class[index].value);
  }
  for (std::size_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    EXPECT_EQ(actual.active.candidate_head[index].value,
              expected.active.candidate_head[index].value);
  }
  EXPECT_EQ(actual.active.policy_word, expected.active.policy_word);

  const nalloc_page_arena &actual_arena = actual.domain.arena;
  const nalloc_page_arena &expected_arena = expected.domain.arena;
  EXPECT_EQ(actual_arena.owner.value, expected_arena.owner.value);
  EXPECT_EQ(actual_arena.chunk_count, expected_arena.chunk_count);
  EXPECT_EQ(actual_arena.cursor, expected_arena.cursor);
  EXPECT_EQ(actual_arena.described_chunk_mask,
            expected_arena.described_chunk_mask);
  EXPECT_EQ(actual_arena.reserved, expected_arena.reserved);
  for (std::size_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++index) {
    EXPECT_EQ(actual_arena.entries[index].chunk.value,
              expected_arena.entries[index].chunk.value);
    EXPECT_EQ(actual_arena.entries[index].generation,
              expected_arena.entries[index].generation);
    EXPECT_EQ(actual_arena.padding[index], expected_arena.padding[index]);
  }

  EXPECT_EQ(actual.next_group, expected.next_group);
  EXPECT_EQ(actual.next_local, expected.next_local);
  EXPECT_EQ(actual.state, expected.state);
  EXPECT_EQ(actual.reserved, expected.reserved);
}

class SmallRuntimePlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr ||
        nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                         &layout_) != NALLOC_VM_OK) {
      return;
    }
    if (nalloc_node_pool_bootstrap(
            backend_, &layout_,
            {0U, runtime_group_count, runtime_first_slot, runtime_slot_count},
            &pool_)
            .outcome != NALLOC_NODE_POOL_BOOTSTRAP_READY) {
      return;
    }
    for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
      const nalloc_class_id size_class = nalloc_class_id_make(value);
      const std::uint16_t slots = nalloc_size_class_slot_count(
          nalloc_size_class_record_for(size_class));
      density_[value] = {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U),
                         false, 0U};
    }
    runtime_ = {&layout_, &pool_, backend_, density_.data(), 2U, 0U};
    ready_ = nalloc_thread_initialize(&thread_) &&
             nalloc_small_runtime_is_canonical(&runtime_);
  }

  void TearDown() override {
    if (ready_ && thread_.state == NALLOC_THREAD_REGISTERED) {
      EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome,
                NALLOC_SMALL_OK);
    }
    if (nalloc_node_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_node_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_runtime() {
    if (!ready_) {
      GTEST_SKIP() << "platform could not bootstrap small runtime";
    }
    ASSERT_EQ(nalloc_thread_register(&runtime_, 0U, &thread_).outcome,
              NALLOC_SMALL_OK);
  }

  std::uintptr_t allocate(std::size_t size) {
    std::uintptr_t address = 0U;
    if (!nalloc_small_allocate_unchecked(&thread_, &layout_, size, &address)) {
      EXPECT_EQ(nalloc_small_allocate_refill_unchecked(&runtime_, &thread_,
                                                       size, &address)
                    .outcome,
                NALLOC_SMALL_OK);
    }
    return address;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  std::array<nalloc_slab_density_policy, NALLOC_SIZE_CLASS_COUNT> density_{};
  nalloc_small_runtime runtime_{};
  nalloc_thread thread_{};
  bool ready_{};
};

TEST(SmallRuntime, FreezesCompactPointerFreeThreadLayout) {
  EXPECT_EQ(sizeof(nalloc_thread), NALLOC_THREAD_BYTES);
  EXPECT_EQ(sizeof(nalloc_thread), 424U);
  EXPECT_EQ(sizeof(nalloc_small_reaper), NALLOC_SMALL_REAPER_BYTES);
  EXPECT_EQ(sizeof(nalloc_small_reaper), 88U);
  EXPECT_EQ(offsetof(nalloc_thread, active), 0U);
  EXPECT_EQ(offsetof(nalloc_thread, domain), 336U);
  EXPECT_EQ(sizeof(nalloc_small_result), 2U);
  EXPECT_FALSE(nalloc_thread_initialize(nullptr));

  nalloc_thread thread{};
  ASSERT_TRUE(nalloc_thread_initialize(&thread));
  EXPECT_EQ(thread.state, NALLOC_THREAD_INACTIVE);
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&thread.domain));
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    EXPECT_TRUE(nalloc_active_ref_is_exhausted(thread.active.by_class[value]));
    EXPECT_FALSE(nalloc_page_id_is_valid(thread.active.candidate_head[value]));
  }
}

TEST_F(SmallRuntimePlatform,
       RegistersRefillsAllocatesReturnsAndClosesWithoutPayloadBookkeeping) {
  require_runtime();
  ASSERT_TRUE(nalloc_thread_is_canonical(&runtime_, &thread_));
  EXPECT_EQ(thread_.domain.arena.chunk_count, 0U);

  const std::uintptr_t address = allocate(64U);
  ASSERT_NE(address, 0U);
  EXPECT_EQ(address % 64U, 0U);
  EXPECT_EQ(thread_.domain.arena.chunk_count, 1U);
  // Test code acts as the user and verifies allocator free leaves payload
  // untouched.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto *const payload = reinterpret_cast<std::uint8_t *>(address);
  payload[0] = 0x5aU;
  payload[63] = 0xa5U;

  nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  EXPECT_EQ(payload[0], 0x5aU);
  EXPECT_EQ(payload[63], 0xa5U);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(thread_.state, NALLOC_THREAD_INACTIVE);
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&thread_.domain));
  EXPECT_TRUE(nalloc_thread_is_canonical(&runtime_, &thread_));
}

TEST_F(SmallRuntimePlatform, RejectsUnsupportedSizesAndInvalidContexts) {
  require_runtime();
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7272};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(
      nalloc_small_allocate_slow(&runtime_, &thread_, 0U, &unchanged).outcome,
      NALLOC_SMALL_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(nalloc_small_allocate_slow(&runtime_, &thread_,
                                       NALLOC_SIZE_CLASS_SMALL_LIMIT + 1U,
                                       &unchanged)
                .outcome,
            NALLOC_SMALL_UNSUPPORTED_SIZE);
  EXPECT_EQ(unchanged, sentinel);

  nalloc_small_runtime invalid = runtime_;
  invalid.claim_attempt_budget = 0U;
  EXPECT_FALSE(nalloc_small_runtime_is_canonical(&invalid));
  EXPECT_EQ(
      nalloc_small_allocate_slow(&invalid, &thread_, 64U, &unchanged).outcome,
      NALLOC_SMALL_INVALID);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_FALSE(nalloc_small_deallocate_checked(&runtime_, &thread_,
                                               layout_.geometry.user_base));
}

TEST_F(SmallRuntimePlatform, EveryGeneratedClassUsesTheIntegratedPath) {
  require_runtime();
  std::array<std::uintptr_t, NALLOC_SIZE_CLASS_COUNT> objects{};
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    const std::size_t size =
        nalloc_size_class_size(nalloc_size_class_record_for(size_class));
    objects[value] = allocate(size);
    ASSERT_NE(objects[value], 0U) << "class " << static_cast<unsigned>(value);
    EXPECT_EQ(objects[value] % NALLOC_SIZE_CLASS_MIN_ALIGNMENT, 0U);
  }
  for (const std::uintptr_t address : objects) {
    ASSERT_TRUE(nalloc_small_deallocate_checked(&runtime_, &thread_, address));
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CrossOwnerReturnDrainsOnActiveExhaustion) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const std::uintptr_t object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  ASSERT_NE(object, 0U);
  // Test code acts as the user; allocator routing must preserve this byte.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(object) = UINT8_C(0x9c);
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, object);

  std::uintptr_t exhausted = 0U;
  EXPECT_FALSE(nalloc_small_allocate_unchecked(
      &thread_, &layout_, NALLOC_SIZE_CLASS_SMALL_LIMIT, &exhausted));
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_allocate_refill_unchecked(
                &runtime_, &thread_, NALLOC_SIZE_CLASS_SMALL_LIMIT, &reused)
                .outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reused, object);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(reused), UINT8_C(0x9c));
  // NOLINTEND(performance-no-int-to-ptr)

  nalloc_small_deallocate_unchecked(&thread_, &layout_, reused);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       RemoteReturnAndOwnerDrainDoNotAccessProtectedPayloadPages) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const std::uintptr_t object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  ASSERT_NE(object, 0U);
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, object);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk_unchecked(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  const std::uintptr_t slab_base =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, anchor);
  const std::size_t slab_bytes =
      nalloc_size_class_slab_bytes(nalloc_size_class_record_for(size_class));

  ASSERT_EQ(size_class.value, NALLOC_SIZE_CLASS_COUNT - 1U);
  ASSERT_EQ(object, slab_base);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, slab_base, slab_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, object);
  std::uintptr_t reused = 0U;
  const nalloc_small_result refill = nalloc_small_allocate_refill_unchecked(
      &runtime_, &thread_, NALLOC_SIZE_CLASS_SMALL_LIMIT, &reused);

  ASSERT_EQ(nalloc_vm_protect(backend_, slab_base, slab_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(refill.outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(reused, object);
  nalloc_small_deallocate_unchecked(&thread_, &layout_, reused);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       AbandonRemoteReturnAndReaperDoNotAccessProtectedPayloadPages) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const std::uintptr_t object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  ASSERT_NE(object, 0U);
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, object);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk_unchecked(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  const std::uintptr_t slab_base =
      nalloc_geometry_page_address_unchecked(&layout_.geometry, anchor);
  const std::size_t slab_bytes =
      nalloc_size_class_slab_bytes(nalloc_size_class_record_for(size_class));
  ASSERT_EQ(
      nalloc_vm_protect(backend_, slab_base, slab_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  EXPECT_EQ(nalloc_thread_abandon(&runtime_, &thread_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_NOT_EMPTY);
  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, object);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);

  ASSERT_EQ(nalloc_vm_protect(backend_, slab_base, slab_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, ConcurrentRemoteFanInReturnsEveryActiveSlot) {
  require_runtime();
  constexpr std::size_t peer_count = 4U;
  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const std::size_t size =
      nalloc_size_class_size(nalloc_size_class_record_for(size_class));
  const std::size_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  std::vector<std::uintptr_t> original;
  original.reserve(slot_count);
  for (std::size_t slot = 0U; slot < slot_count; ++slot) {
    original.push_back(allocate(size));
  }
  std::uintptr_t exhausted = 0U;
  ASSERT_FALSE(
      nalloc_small_allocate_unchecked(&thread_, &layout_, size, &exhausted));

  std::array<nalloc_thread, peer_count> peers{};
  std::array<std::thread, peer_count> workers;
  for (std::size_t peer = 0U; peer < peer_count; ++peer) {
    ASSERT_TRUE(nalloc_thread_initialize(&peers[peer]));
    ASSERT_EQ(nalloc_thread_register(&runtime_,
                                     static_cast<std::uint16_t>(peer + 1U),
                                     &peers[peer])
                  .outcome,
              NALLOC_SMALL_OK);
  }
  for (std::size_t peer = 0U; peer < peer_count; ++peer) {
    workers[peer] = std::thread([&, peer] {
      for (std::size_t slot = peer; slot < original.size();
           slot += peer_count) {
        nalloc_small_deallocate_routed_unchecked(&peers[peer], &layout_,
                                                 original[slot]);
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }

  std::vector<std::uintptr_t> reused;
  reused.reserve(slot_count);
  for (std::size_t slot = 0U; slot < slot_count; ++slot) {
    reused.push_back(allocate(size));
  }
  std::sort(original.begin(), original.end());
  std::sort(reused.begin(), reused.end());
  EXPECT_EQ(reused, original);

  for (const std::uintptr_t address : reused) {
    nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  }
  for (auto &peer : peers) {
    EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CloseDrainsRemoteReturnsFromNonActiveSlab) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const std::size_t size =
      nalloc_size_class_size(nalloc_size_class_record_for(size_class));
  const std::size_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  std::vector<std::uintptr_t> first_slab;
  first_slab.reserve(slot_count);
  for (std::size_t slot = 0U; slot < slot_count; ++slot) {
    first_slab.push_back(allocate(size));
  }
  const nalloc_page_id old_anchor =
      nalloc_active_slab_page_unchecked(&thread_.active, size_class);
  const std::uintptr_t replacement = allocate(size);
  ASSERT_FALSE(nalloc_page_id_equal(
      old_anchor,
      nalloc_active_slab_page_unchecked(&thread_.active, size_class)));

  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, first_slab.back());
  first_slab.pop_back();
  for (const std::uintptr_t address : first_slab) {
    nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  }
  nalloc_small_deallocate_unchecked(&thread_, &layout_, replacement);

  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, ClosePreflightPreservesLiveState) {
  require_runtime();
  const std::uintptr_t first = allocate(16U);
  const std::uintptr_t second = allocate(32768U);
  const nalloc_thread before = thread_;

  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome,
            NALLOC_SMALL_NOT_EMPTY);
  expect_thread_equal(thread_, before);
  nalloc_small_deallocate_unchecked(&thread_, &layout_, first);
  nalloc_small_deallocate_unchecked(&thread_, &layout_, second);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CloseQuarantinesWrongOwnerSlabDescriptor) {
  require_runtime();
  const std::uintptr_t address = allocate(64U);
  const nalloc_page_id page =
      nalloc_geometry_page_id_unchecked(&layout_.geometry, address);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor_unchecked(&layout_.geometry, page);
  // Test code injects external-metadata corruption and restores it so fixture
  // cleanup retains exact ownership.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  auto *const descriptor =
      reinterpret_cast<nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_page_descriptor saved = *descriptor;
  nalloc_page_descriptor wrong_owner{};
  ASSERT_TRUE(nalloc_page_descriptor_make_slab(
      {nalloc_owner_token_make(thread_.domain.arena.owner.value + 1U),
       nalloc_page_descriptor_slab_anchor(saved),
       nalloc_page_descriptor_slab_class(saved),
       nalloc_page_descriptor_slab_shape(saved),
       nalloc_page_descriptor_slab_flags(saved)},
      &wrong_owner));
  const nalloc_class_id size_class = nalloc_page_descriptor_slab_class(saved);
  const std::uint8_t slab_pages =
      nalloc_size_class_record_for(size_class)->slab_pages;
  for (std::uint8_t page_index = 0U; page_index < slab_pages; ++page_index) {
    descriptor[page_index] = wrong_owner;
  }

  const nalloc_thread before = thread_;
  ASSERT_TRUE(nalloc_thread_is_canonical(&runtime_, &thread_));
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome,
            NALLOC_SMALL_QUARANTINED);
  expect_thread_equal(thread_, before);

  for (std::uint8_t page_index = 0U; page_index < slab_pages; ++page_index) {
    descriptor[page_index] = saved;
  }
  nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CloseNeverWaitsForOutstandingPublisher) {
  require_runtime();
  nalloc_owner_registry_record *record = nullptr;
  const nalloc_owner_token token = thread_.domain.arena.owner;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout_, token, &record));
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(record, token),
            NALLOC_OWNER_REGISTRY_OK);

  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome,
            NALLOC_SMALL_RETRYABLE);
  EXPECT_EQ(thread_.state, NALLOC_THREAD_REGISTERED);
  ASSERT_EQ(nalloc_owner_registry_publisher_release(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, OneSlotClassAutomaticallyGrowsPastOneChunk) {
  require_runtime();
  std::vector<std::uintptr_t> objects;
  objects.reserve(65U);
  for (std::size_t index = 0U; index < 65U; ++index) {
    objects.push_back(allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT));
  }
  EXPECT_EQ(thread_.domain.arena.chunk_count, 2U);
  for (const std::uintptr_t address : objects) {
    nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       HardCapacitySweepFindsAnOlderRemoteReturnBeforeFailure) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const nalloc_size_class_record *const record = nalloc_size_class_record_for(
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U));
  const std::size_t object_count =
      static_cast<std::size_t>(NALLOC_PAGE_ARENA_CHUNK_CAPACITY) *
      NALLOC_CHUNK_PAGES / record->slab_pages;
  std::vector<std::uintptr_t> objects;
  objects.reserve(object_count);
  for (std::size_t index = 0U; index < object_count; ++index) {
    const std::uintptr_t address = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
    ASSERT_NE(address, 0U);
    objects.push_back(address);
  }
  ASSERT_EQ(thread_.domain.arena.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);

  const std::uintptr_t oldest = objects.front();
  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, oldest);
  const std::uintptr_t reused = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  EXPECT_EQ(reused, oldest);

  objects.front() = reused;
  for (const std::uintptr_t address : objects) {
    nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, RandomOperationsMatchIndependentLiveSet) {
  require_runtime();
  struct Live {
    std::uintptr_t address;
    std::size_t size;
  };
  std::vector<Live> live;
  live.reserve(1024U);
  std::uint32_t random = UINT32_C(0xa84d2e61);
  const auto next_random = [&random] {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    return random;
  };

  for (std::size_t operation = 0U; operation < 5000U; ++operation) {
    const bool should_allocate =
        live.empty() || (live.size() < 400U && (next_random() & 3U) != 0U);
    if (should_allocate) {
      const std::size_t size =
          static_cast<std::size_t>(next_random() %
                                   NALLOC_SIZE_CLASS_SMALL_LIMIT) +
          1U;
      const std::uintptr_t address = allocate(size);
      ASSERT_NE(address, 0U);
      const auto duplicate =
          std::find_if(live.begin(), live.end(), [address](const Live &entry) {
            return entry.address == address;
          });
      ASSERT_EQ(duplicate, live.end());
      live.push_back({address, size});
    } else {
      const std::size_t index = next_random() % live.size();
      nalloc_small_deallocate_unchecked(&thread_, &layout_,
                                        live[index].address);
      live[index] = live.back();
      live.pop_back();
    }
  }
  for (const Live &entry : live) {
    nalloc_small_deallocate_unchecked(&thread_, &layout_, entry.address);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       AbandonedEmptySlabIsReclaimedAndRegistrySlotCanBeReused) {
  require_runtime();
  const std::uintptr_t address = allocate(64U);
  const nalloc_owner_token old_owner = thread_.domain.arena.owner;
  std::uint16_t old_slot = 0U;
  std::uint32_t old_generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(old_owner, &old_slot,
                                                 &old_generation));
  EXPECT_EQ(old_slot, runtime_first_slot);
  nalloc_small_deallocate_unchecked(&thread_, &layout_, address);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_thread_abandon(&runtime_, &thread_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(thread_.state, NALLOC_THREAD_INACTIVE);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);

  ASSERT_EQ(nalloc_thread_register(&runtime_, 0U, &thread_).outcome,
            NALLOC_SMALL_OK);
  std::uint16_t new_slot = 0U;
  std::uint32_t new_generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(thread_.domain.arena.owner,
                                                 &new_slot, &new_generation));
  EXPECT_EQ(new_slot, old_slot);
  EXPECT_GT(new_generation, old_generation);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       LiveAbandonedSlabIsRepublishedUntilFinalRemoteReturn) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);
  const std::uintptr_t address = allocate(64U);
  // The test acts as the user; abandonment, reaping, and remote free must not
  // use the payload for allocator bookkeeping.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(address) = UINT8_C(0xa7);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_owner_token owner = thread_.domain.arena.owner;

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_thread_abandon(&runtime_, &thread_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_NOT_EMPTY);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(address), UINT8_C(0xa7));
  // NOLINTEND(performance-no-int-to-ptr)

  nalloc_owner_registry_record *record = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout_, owner, &record));
  nalloc_owner_registry_snapshot snapshot{};
  ASSERT_TRUE(nalloc_owner_registry_snapshot_read(record, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_OWNER_REGISTRY_ABANDONED);

  nalloc_small_deallocate_routed_unchecked(&peer, &layout_, address);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(address), UINT8_C(0xa7));
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       ReaperRetainsClosingDomainUntilPausedPublisherReleases) {
  require_runtime();
  const std::uintptr_t address = allocate(64U);
  nalloc_small_deallocate_unchecked(&thread_, &layout_, address);
  const nalloc_owner_token owner = thread_.domain.arena.owner;
  nalloc_owner_registry_record *record = nullptr;
  ASSERT_TRUE(nalloc_registry_plane_resolve_token(&layout_, owner, &record));
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(record, owner),
            NALLOC_OWNER_REGISTRY_OK);

  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_thread_abandon(&runtime_, &thread_).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_RETRYABLE);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_CLAIMED);
  EXPECT_EQ(reaper.domain.arena.chunk_count, 0U);
  EXPECT_TRUE(nalloc_small_reaper_is_canonical(&runtime_, &reaper));

  ASSERT_EQ(nalloc_owner_registry_publisher_release(record, owner),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
}

TEST_F(SmallRuntimePlatform,
       ConcurrentFinalRemoteReturnsRaceWithReaperWithoutLoss) {
  require_runtime();
  constexpr std::size_t peer_count = 4U;
  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const std::size_t size =
      nalloc_size_class_size(nalloc_size_class_record_for(size_class));
  const std::size_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  std::vector<std::uintptr_t> objects;
  objects.reserve(slot_count);
  for (std::size_t slot = 0U; slot < slot_count; ++slot) {
    objects.push_back(allocate(size));
  }

  std::array<nalloc_thread, peer_count> peers{};
  std::array<std::thread, peer_count> workers;
  for (std::size_t peer = 0U; peer < peer_count; ++peer) {
    ASSERT_TRUE(nalloc_thread_initialize(&peers[peer]));
    ASSERT_EQ(nalloc_thread_register(&runtime_,
                                     static_cast<std::uint16_t>(peer + 1U),
                                     &peers[peer])
                  .outcome,
              NALLOC_SMALL_OK);
  }
  nalloc_small_reaper reaper{};
  ASSERT_TRUE(nalloc_small_reaper_initialize(&reaper));
  ASSERT_EQ(nalloc_thread_abandon(&runtime_, &thread_).outcome,
            NALLOC_SMALL_OK);

  std::atomic<bool> start{false};
  for (std::size_t peer = 0U; peer < peer_count; ++peer) {
    workers[peer] = std::thread([&, peer] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t slot = peer; slot < objects.size(); slot += peer_count) {
        nalloc_small_deallocate_routed_unchecked(&peers[peer], &layout_,
                                                 objects[slot]);
      }
    });
  }
  start.store(true, std::memory_order_release);

  bool reclaimed = false;
  for (std::size_t attempt = 0U; attempt < 10000U && !reclaimed; ++attempt) {
    const nalloc_small_result result =
        nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U);
    if (result.outcome != NALLOC_SMALL_NOT_EMPTY &&
        result.outcome != NALLOC_SMALL_OK) {
      ADD_FAILURE() << "unexpected reaper outcome "
                    << static_cast<unsigned>(result.outcome);
      break;
    }
    reclaimed = result.outcome == NALLOC_SMALL_OK;
    if (!reclaimed) {
      std::this_thread::yield();
    }
  }
  for (auto &worker : workers) {
    worker.join();
  }
  if (!reclaimed) {
    reclaimed =
        nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome ==
        NALLOC_SMALL_OK;
  }
  EXPECT_TRUE(reclaimed);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  for (auto &peer : peers) {
    EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  }
}

} // namespace
