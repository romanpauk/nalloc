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
  for (std::size_t index = 0U; index < NALLOC_SMALL_SLABS_SLOT_COUNT; ++index) {
    EXPECT_EQ(actual.small.slab[index].value, expected.small.slab[index].value);
  }
  for (std::size_t index = 0U; index < NALLOC_SIZE_CLASS_COUNT; ++index) {
    EXPECT_EQ(actual.small.reuse_tail[index].value,
              expected.small.reuse_tail[index].value);
  }
  EXPECT_EQ(actual.small.policy_word, expected.small.policy_word);
  EXPECT_EQ(actual.large_active.cursor.next_slot.value,
            expected.large_active.cursor.next_slot.value);
  EXPECT_EQ(actual.large_active.cursor.available_slots,
            expected.large_active.cursor.available_slots);
  EXPECT_EQ(actual.large_active.container.value,
            expected.large_active.container.value);
  EXPECT_EQ(actual.large_active.candidate_head.value,
            expected.large_active.candidate_head.value);
  EXPECT_EQ(actual.large_active.candidate_tail.value,
            expected.large_active.candidate_tail.value);
  EXPECT_EQ(actual.large_active.live_count, expected.large_active.live_count);

  const nalloc_page_arena &actual_arena = actual.domain.arena;
  const nalloc_page_arena &expected_arena = expected.domain.arena;
  EXPECT_EQ(actual_arena.owner.value, expected_arena.owner.value);
  EXPECT_EQ(actual_arena.chunk_count, expected_arena.chunk_count);
  EXPECT_EQ(actual_arena.cursor, expected_arena.cursor);
  EXPECT_EQ(actual_arena.described_chunk_mask,
            expected_arena.described_chunk_mask);
  EXPECT_EQ(actual_arena.isolated_chunk_mask,
            expected_arena.isolated_chunk_mask);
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
                         true, 0U};
    }
    nalloc_node_pool_components node{};
    if (!nalloc_node_pool_resolve(&pool_, &layout_, &node)) {
      return;
    }
    runtime_ = {
        &layout_, &pool_, node.maintenance, backend_, density_.data(), nullptr,
        2U,       0U};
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
    if (!nalloc_small_allocate(&thread_, &layout_, size, &address)) {
      EXPECT_EQ(
          nalloc_small_allocate_class_transition(
              &runtime_, &thread_, nalloc_size_class_map_small(size), &address)
              .outcome,
          NALLOC_SMALL_OK);
    }
    return address;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
  std::array<nalloc_small_slab_density_policy, NALLOC_SIZE_CLASS_COUNT>
      density_{};
  nalloc_small_runtime runtime_{};
  nalloc_thread thread_{};
  bool ready_{};
};

TEST(SmallRuntime, FreezesCompactPointerFreeThreadLayout) {
  EXPECT_EQ(sizeof(nalloc_thread), NALLOC_THREAD_BYTES);
  EXPECT_EQ(sizeof(nalloc_thread), 448U);
  EXPECT_EQ(sizeof(nalloc_small_reaper), NALLOC_SMALL_REAPER_BYTES);
  EXPECT_EQ(sizeof(nalloc_small_reaper), 88U);
  EXPECT_EQ(offsetof(nalloc_thread, small), 0U);
  EXPECT_EQ(offsetof(nalloc_thread, large_active), 336U);
  EXPECT_EQ(offsetof(nalloc_thread, domain), 360U);
  EXPECT_EQ(sizeof(nalloc_small_result), 2U);
  EXPECT_FALSE(nalloc_thread_initialize(nullptr));

  nalloc_thread thread{};
  ASSERT_TRUE(nalloc_thread_initialize(&thread));
  EXPECT_EQ(thread.state, NALLOC_THREAD_INACTIVE);
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&thread.domain));
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread.small.slab[value]));
    EXPECT_TRUE(nalloc_small_slabs_reuse_queue_is_empty(
        &thread.small, nalloc_class_id_make(value)));
  }
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread.large_active.container));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread.large_active.candidate_head));
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(thread.large_active.candidate_tail));
  EXPECT_EQ(thread.large_active.cursor.available_slots, 0U);
  EXPECT_EQ(thread.large_active.live_count, 0U);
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

  nalloc_small_deallocate(&thread_, &layout_, address);
  EXPECT_EQ(payload[0], 0x5aU);
  EXPECT_EQ(payload[63], 0xa5U);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(thread_.state, NALLOC_THREAD_INACTIVE);
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&thread_.domain));
  EXPECT_TRUE(nalloc_thread_is_canonical(&runtime_, &thread_));
}

TEST_F(SmallRuntimePlatform, RejectsInvalidValidatedReturnContext) {
  require_runtime();
  nalloc_small_runtime invalid = runtime_;
  invalid.claim_attempt_budget = 0U;
  EXPECT_FALSE(nalloc_small_runtime_is_canonical(&invalid));
  EXPECT_FALSE(nalloc_small_try_deallocate(&runtime_, &thread_,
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
    ASSERT_TRUE(nalloc_small_try_deallocate(&runtime_, &thread_, address));
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CrossOwnerReturnDrainsOnSlabExhaustion) {
  require_runtime();
  nalloc_thread peer{};
  ASSERT_TRUE(nalloc_thread_initialize(&peer));
  ASSERT_EQ(nalloc_thread_register(&runtime_, 1U, &peer).outcome,
            NALLOC_SMALL_OK);

  const nalloc_size_class_record *const record = nalloc_size_class_record_for(
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U));
  std::vector<std::uintptr_t> objects;
  objects.reserve(nalloc_size_class_slot_count(record));
  const std::uintptr_t object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  ASSERT_NE(object, 0U);
  objects.push_back(object);
  while (objects.size() < nalloc_size_class_slot_count(record)) {
    objects.push_back(allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT));
  }
  // Test code acts as the user; allocator routing must preserve this byte.
  // NOLINTBEGIN(performance-no-int-to-ptr)
  *reinterpret_cast<std::uint8_t *>(object) = UINT8_C(0x9c);
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_small_deallocate_routed(&peer, &layout_, object);

  std::uintptr_t exhausted = 0U;
  EXPECT_FALSE(nalloc_small_allocate(
      &thread_, &layout_, NALLOC_SIZE_CLASS_SMALL_LIMIT, &exhausted));
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_allocate_class_transition(
                &runtime_, &thread_,
                nalloc_size_class_map_small(NALLOC_SIZE_CLASS_SMALL_LIMIT),
                &reused)
                .outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reused, object);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(reused), UINT8_C(0x9c));
  // NOLINTEND(performance-no-int-to-ptr)

  nalloc_small_deallocate(&thread_, &layout_, reused);
  for (std::size_t index = 1U; index < objects.size(); ++index) {
    nalloc_small_deallocate(&thread_, &layout_, objects[index]);
  }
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

  const nalloc_size_class_record *const largest = nalloc_size_class_record_for(
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U));
  std::vector<std::uintptr_t> objects;
  objects.reserve(nalloc_size_class_slot_count(largest));
  const std::uintptr_t object = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  ASSERT_NE(object, 0U);
  objects.push_back(object);
  while (objects.size() < nalloc_size_class_slot_count(largest)) {
    objects.push_back(allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT));
  }
  const nalloc_page_id page =
      nalloc_geometry_page_id(&layout_.geometry, object);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout_.geometry, page);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  const std::uintptr_t slab_base =
      nalloc_geometry_page_address(&layout_.geometry, anchor);
  const std::size_t slab_bytes =
      nalloc_size_class_slab_bytes(nalloc_size_class_record_for(size_class));

  ASSERT_EQ(size_class.value, NALLOC_SIZE_CLASS_COUNT - 1U);
  ASSERT_EQ(object, slab_base);
  ASSERT_EQ(
      nalloc_vm_protect(backend_, slab_base, slab_bytes, NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  nalloc_small_deallocate_routed(&peer, &layout_, object);
  std::uintptr_t reused = 0U;
  const nalloc_small_result refill = nalloc_small_allocate_class_transition(
      &runtime_, &thread_,
      nalloc_size_class_map_small(NALLOC_SIZE_CLASS_SMALL_LIMIT), &reused);

  ASSERT_EQ(nalloc_vm_protect(backend_, slab_base, slab_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(refill.outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(reused, object);
  nalloc_small_deallocate(&thread_, &layout_, reused);
  for (std::size_t index = 1U; index < objects.size(); ++index) {
    nalloc_small_deallocate(&thread_, &layout_, objects[index]);
  }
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
      nalloc_geometry_page_id(&layout_.geometry, object);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout_.geometry, page);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  const nalloc_page_descriptor descriptor =
      *reinterpret_cast<const nalloc_page_descriptor *>(descriptor_address);
  // NOLINTEND(performance-no-int-to-ptr)
  const nalloc_class_id size_class =
      nalloc_page_descriptor_slab_class(descriptor);
  const nalloc_page_id anchor = nalloc_geometry_page_id_in_same_chunk(
      page, nalloc_page_descriptor_slab_anchor(descriptor));
  const std::uintptr_t slab_base =
      nalloc_geometry_page_address(&layout_.geometry, anchor);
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
  nalloc_small_deallocate_routed(&peer, &layout_, object);
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);

  ASSERT_EQ(nalloc_vm_protect(backend_, slab_base, slab_bytes,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, ConcurrentRemoteFanInReturnsEverySlabSlot) {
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
  ASSERT_FALSE(nalloc_small_allocate(&thread_, &layout_, size, &exhausted));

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
        nalloc_small_deallocate_routed(&peers[peer], &layout_, original[slot]);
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
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  for (auto &peer : peers) {
    EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CloseDrainsRemoteReturnsFromQueuedSlab) {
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
      nalloc_small_slabs_page(&thread_.small, size_class);
  const std::uintptr_t replacement = allocate(size);
  ASSERT_FALSE(nalloc_page_id_equal(
      old_anchor, nalloc_small_slabs_page(&thread_.small, size_class)));

  nalloc_small_deallocate_routed(&peer, &layout_, first_slab.back());
  first_slab.pop_back();
  for (const std::uintptr_t address : first_slab) {
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  nalloc_small_deallocate(&thread_, &layout_, replacement);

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
  nalloc_small_deallocate(&thread_, &layout_, first);
  nalloc_small_deallocate(&thread_, &layout_, second);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, CloseQuarantinesWrongOwnerSlabDescriptor) {
  require_runtime();
  const std::uintptr_t address = allocate(64U);
  const nalloc_page_id page =
      nalloc_geometry_page_id(&layout_.geometry, address);
  const std::uintptr_t descriptor_address =
      nalloc_geometry_descriptor(&layout_.geometry, page);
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
  nalloc_small_deallocate(&thread_, &layout_, address);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform, LargestClassAutomaticallyGrowsPastOneChunk) {
  require_runtime();
  std::vector<std::uintptr_t> objects;
  objects.reserve(65U);
  for (std::size_t index = 0U; index < 65U; ++index) {
    objects.push_back(allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT));
  }
  EXPECT_EQ(thread_.domain.arena.chunk_count, 2U);
  for (const std::uintptr_t address : objects) {
    nalloc_small_deallocate(&thread_, &layout_, address);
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
      NALLOC_CHUNK_PAGES / record->slab_pages *
      nalloc_size_class_slot_count(record);
  std::vector<std::uintptr_t> objects;
  objects.reserve(object_count);
  for (std::size_t index = 0U; index < object_count; ++index) {
    const std::uintptr_t address = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
    ASSERT_NE(address, 0U);
    objects.push_back(address);
  }
  ASSERT_EQ(thread_.domain.arena.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);

  const std::uintptr_t oldest = objects.front();
  nalloc_small_deallocate_routed(&peer, &layout_, oldest);
  const std::uintptr_t reused = allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT);
  EXPECT_EQ(reused, oldest);

  objects.front() = reused;
  for (const std::uintptr_t address : objects) {
    nalloc_small_deallocate(&thread_, &layout_, address);
  }
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &thread_).outcome, NALLOC_SMALL_OK);
}

TEST_F(SmallRuntimePlatform,
       FullArenaRecyclesEmptySlabsBeforeCrossClassGrowth) {
  require_runtime();
  const nalloc_class_id largest =
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(largest);
  const std::size_t object_count =
      static_cast<std::size_t>(NALLOC_PAGE_ARENA_CHUNK_CAPACITY) *
      NALLOC_CHUNK_PAGES / record->slab_pages *
      nalloc_size_class_slot_count(record);
  std::vector<std::uintptr_t> objects;
  objects.reserve(object_count);
  for (std::size_t index = 0U; index < object_count; ++index) {
    objects.push_back(allocate(NALLOC_SIZE_CLASS_SMALL_LIMIT));
  }
  ASSERT_EQ(thread_.domain.arena.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);
  for (const std::uintptr_t address : objects) {
    nalloc_small_deallocate(&thread_, &layout_, address);
  }

  const std::uintptr_t recycled = allocate(64U);
  ASSERT_NE(recycled, 0U);
  EXPECT_EQ(thread_.domain.arena.chunk_count, NALLOC_PAGE_ARENA_CHUNK_CAPACITY);

  nalloc_small_deallocate(&thread_, &layout_, recycled);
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
      ASSERT_NE(address, 0U) << "operation=" << operation
                             << " live=" << live.size() << " size=" << size;
      const auto duplicate =
          std::find_if(live.begin(), live.end(), [address](const Live &entry) {
            return entry.address == address;
          });
      ASSERT_EQ(duplicate, live.end());
      live.push_back({address, size});
    } else {
      const std::size_t index = next_random() % live.size();
      nalloc_small_deallocate(&thread_, &layout_, live[index].address);
      live[index] = live.back();
      live.pop_back();
    }
  }
  for (const Live &entry : live) {
    nalloc_small_deallocate(&thread_, &layout_, entry.address);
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
  nalloc_small_deallocate(&thread_, &layout_, address);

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

  nalloc_small_deallocate_routed(&peer, &layout_, address);
  // NOLINTBEGIN(performance-no-int-to-ptr)
  EXPECT_EQ(*reinterpret_cast<const std::uint8_t *>(address), UINT8_C(0xa7));
  // NOLINTEND(performance-no-int-to-ptr)
  EXPECT_EQ(nalloc_small_reaper_try_reclaim(&runtime_, &reaper, 0U, 1U).outcome,
            NALLOC_SMALL_OK);
  EXPECT_EQ(reaper.state, NALLOC_SMALL_REAPER_INACTIVE);
  EXPECT_EQ(nalloc_thread_close(&runtime_, &peer).outcome, NALLOC_SMALL_OK);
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
        nalloc_small_deallocate_routed(&peers[peer], &layout_, objects[slot]);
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
