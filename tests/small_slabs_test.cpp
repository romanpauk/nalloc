#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/page_arena.h"
#include "nalloc/internal/small_slabs.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 1U;
constexpr std::uint32_t owner_value = 59U;

bool reset_claim_plane() {
  return nalloc_test_chunk_claim_group_reset(0U, nalloc_chunk_id_make(0U),
                                             NALLOC_CHUNK_CLAIM_CAPACITY) &&
         nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

nalloc_small_slab_density_policy density_policy(nalloc_class_id size_class,
                                                bool allow_sparse = false) {
  const std::uint16_t slots =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  return {static_cast<std::uint16_t>((slots * 3U + 3U) / 4U), allow_sparse, 0U};
}

nalloc_page_id reuse_tail(const nalloc_small_slabs &slabs,
                          const nalloc_page_arena &,
                          nalloc_class_id size_class) {
  return slabs.reuse_tail[size_class.value];
}

class SmallSlabsPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane() ||
        !nalloc_small_slabs_initialize(&slabs_)) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
    if (status_ != NALLOC_VM_OK ||
        !nalloc_page_arena_initialize(&arena_,
                                      nalloc_owner_token_make(owner_value))) {
      return;
    }
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    acquire_ = nalloc_page_arena_acquire_chunk(
        &arena_, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_, 0U,
        0U, group_count, &chunk);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_arena() {
    if (status_ != NALLOC_VM_OK || acquire_.outcome != NALLOC_PAGE_ARENA_OK) {
      GTEST_SKIP() << "platform could not prepare guarded G1 slab";
    }
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_page_arena_result acquire_{NALLOC_PAGE_ARENA_INVALID,
                                    NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
  nalloc_page_arena arena_{};
  nalloc_small_slabs slabs_{};
};

TEST(SmallSlabs, LayoutIsExactAndInitializationUsesInvalidIds) {
  EXPECT_EQ(NALLOC_SMALL_SLABS_REF_BYTES, 164U);
  EXPECT_EQ(NALLOC_SMALL_SLABS_ID_BYTES, 160U);
  EXPECT_EQ(sizeof(nalloc_small_slabs), 336U);
  EXPECT_FALSE(nalloc_small_slabs_initialize(nullptr));
  nalloc_small_slabs slabs{};
  ASSERT_TRUE(nalloc_small_slabs_initialize(&slabs));
  for (const nalloc_slab_ref slab : slabs.slab) {
    EXPECT_TRUE(nalloc_slab_ref_is_exhausted(slab));
  }
  for (const nalloc_page_id tail : slabs.reuse_tail) {
    EXPECT_FALSE(nalloc_page_id_is_valid(tail));
  }
  EXPECT_EQ(slabs.shared_slab_count, 0U);
  EXPECT_EQ(slabs.policy_word, 0U);
}

TEST(SmallSlabs, ZeroInitializedSlabsUseTheExhaustedFastPath) {
  const nalloc_small_slabs slabs{};
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7171};
  std::uintptr_t unchanged = sentinel;

  for (const nalloc_slab_ref slab : slabs.slab) {
    EXPECT_TRUE(nalloc_slab_ref_is_exhausted(slab));
  }
  EXPECT_FALSE(nalloc_small_slabs_allocate(
      &slabs, nullptr, nalloc_class_id_make(0U), &unchanged));
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_FALSE(nalloc_small_slabs_allocate(
      &slabs, nullptr, nalloc_class_id_make(NALLOC_SMALL_SLABS_SENTINEL_CLASS),
      &unchanged));
  EXPECT_EQ(unchanged, sentinel);
}

TEST(SmallSlabs, BiasedReferencesPreserveTheCompleteValidPageIdRange) {
  constexpr std::array pages{
      std::uint32_t{0U},
      std::uint32_t{1U},
      std::uint32_t{NALLOC_PAGE_ID_INVALID_VALUE - 1U},
  };
  for (const std::uint32_t value : pages) {
    const nalloc_page_id page = nalloc_page_id_make(value);
    const nalloc_slab_ref slab = nalloc_slab_ref_from_page(page);
    EXPECT_FALSE(nalloc_slab_ref_is_exhausted(slab));
    EXPECT_TRUE(nalloc_slab_ref_matches_page(slab, page));
    EXPECT_EQ(nalloc_slab_ref_page(slab).value, value);
  }
  EXPECT_EQ(nalloc_slab_ref_from_page(nalloc_page_id_make(0U)).value, 1U);
  EXPECT_EQ(nalloc_slab_ref_from_page(
                nalloc_page_id_make(NALLOC_PAGE_ID_INVALID_VALUE - 1U))
                .value,
            NALLOC_PAGE_ID_INVALID_VALUE);
}

TEST_F(SmallSlabsPlatform, SlowCreateThenFastReusePreservesSelection) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x7171};
  std::uintptr_t unchanged = sentinel;
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  EXPECT_FALSE(nalloc_small_slabs_try_allocate(
      &slabs_, &layout_, nalloc_owner_token_make(owner_value), size_class,
      &unchanged));
  EXPECT_EQ(unchanged, sentinel);

  slabs_.slab[0] = nalloc_slab_ref_from_page(
      nalloc_page_id_make(layout_.geometry.page_count));
  EXPECT_FALSE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.slab[0] = nalloc_slab_ref_exhausted();

  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &first)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id anchor = nalloc_small_slabs_page(&slabs_, size_class);
  ASSERT_TRUE(nalloc_page_id_is_valid(anchor));
  EXPECT_FALSE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value, anchor.value);
  const std::uint64_t saved_policy = slabs_.policy_word;
  EXPECT_FALSE(nalloc_small_slabs_return_slab(&slabs_, &layout_, size_class,
                                              nalloc_page_id_invalid(), first));
  ASSERT_TRUE(nalloc_small_slabs_return_slab(&slabs_, &layout_, size_class,
                                             anchor, first));
  EXPECT_EQ(slabs_.policy_word, saved_policy);

  std::uintptr_t reused = 0U;
  ASSERT_TRUE(
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &reused));
  EXPECT_EQ(reused, first);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value, anchor.value);
  ASSERT_TRUE(nalloc_small_slabs_try_return_local(
      &slabs_, &layout_, nalloc_owner_token_make(owner_value), reused));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
  EXPECT_FALSE(
      nalloc_page_id_is_valid(nalloc_small_slabs_page(&slabs_, size_class)));
}

TEST_F(SmallSlabsPlatform, ReleaseOneEmptyStopsAfterOneCurrentSlab) {
  require_arena();
  EXPECT_EQ(nalloc_small_slabs_release_one_empty(&slabs_, &arena_, &layout_),
            NALLOC_SMALL_SLAB_NO_CAPACITY);

  const nalloc_class_id size_class =
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const std::uint16_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  std::vector<std::uintptr_t> first_slab(slot_count);
  std::uintptr_t second = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &first_slab[0])
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  for (std::uint16_t slot = 1U; slot < slot_count; ++slot) {
    ASSERT_TRUE(nalloc_small_slabs_allocate(&slabs_, &layout_, size_class,
                                            &first_slab[slot]));
  }
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &second)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id current = nalloc_small_slabs_page(&slabs_, size_class);
  ASSERT_TRUE(nalloc_small_slab_try_return_local(
      &layout_, nalloc_owner_token_make(owner_value), second));

  ASSERT_EQ(nalloc_small_slabs_release_one_empty(&slabs_, &arena_, &layout_),
            NALLOC_SMALL_SLAB_OK);
  EXPECT_FALSE(nalloc_page_id_equal(
      current, nalloc_small_slabs_page(&slabs_, size_class)));

  for (const std::uintptr_t address : first_slab) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(
        &layout_, nalloc_owner_token_make(owner_value), address));
  }
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, PolicyWordAndReuseBoundsAreCanonical) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  slabs_.policy_word = UINT64_C(1);
  EXPECT_EQ(nalloc_small_slabs_reorder_mask(&slabs_), 1U);
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));

  slabs_.shared_slab_count = layout_.geometry.page_count + 1U;
  EXPECT_FALSE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.shared_slab_count = 0U;
  slabs_.policy_word |= UINT64_C(1) << 63U;
  EXPECT_FALSE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.policy_word = 0U;
  slabs_.reuse_tail[size_class.value] = nalloc_page_id_make(0U);
  EXPECT_FALSE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.slab[size_class.value] =
      nalloc_slab_ref_from_page(nalloc_page_id_make(1U));
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.reuse_tail[size_class.value] =
      nalloc_page_id_make(layout_.geometry.page_count);
  EXPECT_FALSE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  slabs_.reuse_tail[size_class.value] = nalloc_page_id_invalid();
  slabs_.slab[size_class.value] = nalloc_slab_ref_exhausted();
  EXPECT_FALSE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                              size_class, 0U));
  EXPECT_FALSE(nalloc_small_slabs_poll_remote(
      &slabs_, &arena_, &layout_, size_class,
      NALLOC_SMALL_SLABS_QUEUE_PAGE_CAPACITY + 1U));
}

TEST_F(SmallSlabsPlatform, RemotePollPageAdvancesPastFullSlabsWithoutReturns) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects{};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    SCOPED_TRACE(slab);
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  const std::uint16_t slab_pages =
      nalloc_size_class_record_for(size_class)->slab_pages;
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                             size_class, slab_pages));
  for (const std::uintptr_t object : objects[0]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
  }
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                             size_class, slab_pages));
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                             size_class, slab_pages));

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  ASSERT_TRUE(
      nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner, reused));
  for (std::size_t slab = 1U; slab < objects.size(); ++slab) {
    for (const std::uintptr_t object : objects[slab]) {
      ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                      object));
    }
  }
}

TEST_F(SmallSlabsPlatform,
       RetireEmptyPassDrainsQueuedSlabsWithoutPayloadAccess) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;
  for (std::size_t slab = 0U; slab < anchors.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[slab].push_back(object);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
    const std::uintptr_t payload =
        nalloc_geometry_page_address(&layout_.geometry, anchors[slab]);
    ASSERT_EQ(nalloc_vm_protect(backend_, payload,
                                static_cast<std::size_t>(record->slab_pages) *
                                    layout_.page_size,
                                NALLOC_VM_ACCESS_NONE),
              NALLOC_VM_OK);
  }

  for (std::size_t slab = 0U; slab < 2U; ++slab) {
    for (const std::uintptr_t object : objects[slab]) {
      ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
    }
  }
  ASSERT_TRUE(nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_));
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));

  std::uint32_t retired = 0U;
  for (std::size_t slab = 0U; slab < 2U; ++slab) {
    nalloc_small_slab_snapshot snapshot{};
    retired += nalloc_small_slab_try_snapshot(&layout_, owner, anchors[slab],
                                              &snapshot) !=
               NALLOC_SMALL_SLAB_PROBE_READY;
  }
  EXPECT_EQ(retired, 1U);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[2].value);

  for (const std::uintptr_t object : objects[2]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  ASSERT_TRUE(nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_));
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  for (std::size_t slab = 0U; slab < 2U; ++slab) {
    nalloc_small_slab_snapshot snapshot{};
    EXPECT_NE(nalloc_small_slab_try_snapshot(&layout_, owner, anchors[slab],
                                             &snapshot),
              NALLOC_SMALL_SLAB_PROBE_READY);
  }
  EXPECT_TRUE(nalloc_slab_ref_is_exhausted(slabs_.slab[size_class.value]));
}

TEST(SmallSlabs, RetireEmptyPassRejectsMissingState) {
  nalloc_small_slabs slabs{};
  nalloc_page_arena arena{};
  nalloc_geometry_layout layout{};
  EXPECT_FALSE(nalloc_small_slabs_retire_empty_pass(nullptr, &arena, &layout));
  EXPECT_FALSE(nalloc_small_slabs_retire_empty_pass(&slabs, nullptr, &layout));
  EXPECT_FALSE(nalloc_small_slabs_retire_empty_pass(&slabs, &arena, nullptr));
}

TEST_F(SmallSlabsPlatform,
       RetireEmptyPassRacesWithFinalRemoteReturnsWithoutLoss) {
  require_arena();
  constexpr std::size_t peer_count = 4U;
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::vector<std::uintptr_t> objects;
  objects.reserve(nalloc_size_class_slot_count(record));
  std::uintptr_t object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  objects.push_back(object);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    objects.push_back(object);
  }
  const nalloc_page_id anchor = nalloc_small_slabs_page(&slabs_, size_class);
  ASSERT_EQ(
      nalloc_vm_protect(
          backend_, nalloc_geometry_page_address(&layout_.geometry, anchor),
          static_cast<std::size_t>(record->slab_pages) * layout_.page_size,
          NALLOC_VM_ACCESS_NONE),
      NALLOC_VM_OK);

  std::atomic<bool> start{false};
  std::atomic<bool> returns_ok{true};
  std::atomic<std::size_t> finished{0U};
  std::array<std::thread, peer_count> workers;
  for (std::size_t worker = 0U; worker < workers.size(); ++worker) {
    workers[worker] = std::thread([&, worker] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t slot = worker; slot < objects.size();
           slot += peer_count) {
        if (!nalloc_small_slab_try_return_remote(&layout_, peer,
                                                 objects[slot])) {
          returns_ok.store(false, std::memory_order_relaxed);
        }
      }
      finished.fetch_add(1U, std::memory_order_release);
    });
  }
  start.store(true, std::memory_order_release);

  bool valid = true;
  bool retired = false;
  for (std::size_t attempt = 0U; attempt < 10000U && !retired; ++attempt) {
    valid = nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_);
    if (!valid) {
      break;
    }
    retired = nalloc_slab_ref_is_exhausted(slabs_.slab[size_class.value]);
    if (!retired) {
      std::this_thread::yield();
    }
  }
  for (std::thread &worker : workers) {
    worker.join();
  }
  if (valid && !retired) {
    valid = nalloc_small_slabs_retire_empty_pass(&slabs_, &arena_, &layout_);
    retired = nalloc_slab_ref_is_exhausted(slabs_.slab[size_class.value]);
  }
  EXPECT_TRUE(valid);
  EXPECT_TRUE(retired);
  EXPECT_TRUE(returns_ok.load(std::memory_order_relaxed));
  EXPECT_EQ(finished.load(std::memory_order_acquire), peer_count);
}

TEST_F(SmallSlabsPlatform, RefillPollsRemoteWindowBeforeCreating) {
  require_arena();
  constexpr std::size_t reuse_count = NALLOC_SMALL_SLABS_REFILL_POLL_SLABS;
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, reuse_count + 1U> anchors{};
  std::array<std::vector<std::uintptr_t>, reuse_count + 1U> objects{};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  for (const std::uintptr_t object : objects[reuse_count - 1U]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
  }
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[reuse_count - 1U].value);
}

TEST_F(SmallSlabsPlatform, SparseSlabDoesNotBlockRemoteDiscoveryBehindIt) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, 4U> anchors{};
  std::array<std::vector<std::uintptr_t>, 4U> objects{};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  constexpr std::size_t sparse_returns = 96U;
  for (std::size_t index = 0U; index < sparse_returns; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[0][index]));
  }
  for (const std::uintptr_t object : objects[1]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
  }

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[1].value);
}

TEST_F(SmallSlabsPlatform,
       SparsePrefixLongerThanPollWindowDoesNotRestartDiscovery) {
  require_arena();
  constexpr std::size_t sparse_count =
      NALLOC_SMALL_SLABS_REFILL_POLL_SLABS + 1U;
  constexpr std::size_t remote_index = sparse_count;
  constexpr std::size_t initial_slab_count = sparse_count + 2U;
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, initial_slab_count> anchors{};
  std::array<std::vector<std::uintptr_t>, initial_slab_count> objects{};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  constexpr std::size_t sparse_returns = 96U;
  for (std::size_t slab = 0U; slab < sparse_count; ++slab) {
    for (std::size_t index = 0U; index < sparse_returns; ++index) {
      ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                      objects[slab][index]));
    }
  }
  for (const std::uintptr_t object : objects[remote_index]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
  }
  const nalloc_page_id slab = nalloc_small_slabs_page(&slabs_, size_class);
  const std::uint32_t poll_encoded = anchors[0].value + 1U;
  std::memcpy(nalloc_small_slab_local_record(&layout_, slab)->padding,
              &poll_encoded, sizeof(poll_encoded));

  std::uintptr_t replacement = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &replacement)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_NE(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[remote_index].value);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class,
                                     &replacement)) {
  }

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[remote_index].value);
}

TEST_F(SmallSlabsPlatform, PollDrainsNewRemoteReturnsFromAnAlreadySparseSlab) {
  require_arena();
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::array<nalloc_page_id, 2U> anchors{};
  std::array<std::vector<std::uintptr_t>, 2U> objects{};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  constexpr std::size_t first_return_count = 96U;
  for (std::size_t index = 0U; index < first_return_count; ++index) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_remote(&layout_, peer, objects[0][index]));
  }
  const std::uint16_t slab_pages =
      nalloc_size_class_record_for(size_class)->slab_pages;
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                             size_class, slab_pages));
  EXPECT_EQ(nalloc_small_slab_local_record(&layout_, anchors[0])->cached_count,
            0U);
  EXPECT_EQ(nalloc_local_bitmap_available(
                nalloc_small_slab_local_record(&layout_, anchors[0])),
            first_return_count);

  for (std::size_t index = first_return_count; index < objects[0].size();
       ++index) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_remote(&layout_, peer, objects[0][index]));
  }
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(&slabs_, &arena_, &layout_,
                                             size_class, slab_pages));
  EXPECT_EQ(nalloc_local_bitmap_available(
                nalloc_small_slab_local_record(&layout_, anchors[0])),
            objects[0].size());

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
}

TEST_F(SmallSlabsPlatform, PollReusesRemotelyReturnedOlderFullSlab) {
  require_arena();
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);

  std::vector<std::uintptr_t> old_objects;
  std::uintptr_t old_object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &old_object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  old_objects.push_back(old_object);
  const nalloc_page_id old_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  while (
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &old_object)) {
    old_objects.push_back(old_object);
  }
  std::vector<std::uintptr_t> slab_objects;
  std::uintptr_t slab_object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &slab_object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  slab_objects.push_back(slab_object);
  const nalloc_page_id slab_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class,
                                     &slab_object)) {
    slab_objects.push_back(slab_object);
  }
  ASSERT_FALSE(nalloc_page_id_equal(old_anchor, slab_anchor));

  ASSERT_TRUE(
      nalloc_small_slab_try_return_remote(&layout_, peer, old_objects.front()));
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(reused, old_objects.front());
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            old_anchor.value);

  for (const std::uintptr_t object : slab_objects) {
    ASSERT_TRUE(
        nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner, object));
  }
  ASSERT_TRUE(
      nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner, reused));
  for (std::size_t index = 1U; index < old_objects.size(); ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    old_objects[index]));
  }
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, slab_anchor));
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, old_anchor));
}

TEST_F(SmallSlabsPlatform,
       RefillDoesNotLoseOldestRemoteSlabBehindNewerFullSlabs) {
  require_arena();
  constexpr std::size_t outstanding_slab_count = 4U;
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);

  std::array<nalloc_page_id, outstanding_slab_count> anchors{};
  std::array<std::vector<std::uintptr_t>, outstanding_slab_count> objects{};
  for (std::size_t slab = 0U; slab < outstanding_slab_count; ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    objects[slab].push_back(object);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  for (const std::uintptr_t object : objects.front()) {
    ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
  }
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors.front().value);

  ASSERT_TRUE(
      nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner, reused));
  for (std::size_t slab = 1U; slab < outstanding_slab_count; ++slab) {
    for (const std::uintptr_t object : objects[slab]) {
      ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                      object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform, RepeatedRemoteLanesReachABoundedSlabWorkingSet) {
  require_arena();
  constexpr std::size_t lane_count = 4U;
  constexpr std::size_t round_count = 64U;
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const std::size_t slot_count =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  ASSERT_EQ(slot_count, 256U);

  std::array<std::vector<std::uintptr_t>, lane_count> lanes{};
  std::vector<nalloc_page_id> anchors;
  for (std::size_t round = 0U; round < round_count; ++round) {
    std::vector<std::uintptr_t> &lane = lanes[round % lane_count];
    for (const std::uintptr_t object : lane) {
      ASSERT_TRUE(nalloc_small_slab_try_return_remote(&layout_, peer, object));
    }
    lane.clear();

    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    lane.push_back(object);
    const nalloc_page_id anchor = nalloc_small_slabs_page(&slabs_, size_class);
    if (std::none_of(anchors.begin(), anchors.end(),
                     [anchor](nalloc_page_id prior) {
                       return nalloc_page_id_equal(anchor, prior);
                     })) {
      anchors.push_back(anchor);
    }
    for (std::size_t slot = 1U; slot < slot_count; ++slot) {
      ASSERT_TRUE(
          nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object));
      lane.push_back(object);
    }
  }

  EXPECT_LE(anchors.size(), lane_count + 1U);
}

TEST_F(SmallSlabsPlatform, ExhaustedSlabDrainsRemoteBeforeRefill) {
  require_arena();
  const nalloc_class_id size_class =
      nalloc_class_id_make(NALLOC_SIZE_CLASS_COUNT - 1U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &first)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id anchor = nalloc_small_slabs_page(&slabs_, size_class);
  std::vector<std::uintptr_t> remaining;
  std::uintptr_t exhausted = 0U;
  while (
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &exhausted)) {
    remaining.push_back(exhausted);
  }
  EXPECT_FALSE(
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &exhausted));
  ASSERT_TRUE(nalloc_small_slab_try_return_remote(
      &layout_, nalloc_owner_token_make(owner_value + 1U), first));

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(reused, first);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value, anchor.value);
  EXPECT_EQ(arena_.chunk_count, 1U);

  ASSERT_TRUE(nalloc_small_slabs_try_return_local(
      &slabs_, &layout_, nalloc_owner_token_make(owner_value), reused));
  for (const std::uintptr_t object : remaining) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(
        &slabs_, &layout_, nalloc_owner_token_make(owner_value), object));
  }
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, ExhaustionPublishesReplacementOnlyAfterSuccess) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  std::vector<std::uintptr_t> old_objects;
  old_objects.reserve(nalloc_size_class_slot_count(record));

  std::uintptr_t first = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &first)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  old_objects.push_back(first);
  const nalloc_page_id old_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  for (;;) {
    std::uintptr_t object = 0U;
    if (!nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      break;
    }
    old_objects.push_back(object);
  }
  ASSERT_EQ(old_objects.size(), nalloc_size_class_slot_count(record));

  constexpr std::uintptr_t sentinel = std::uintptr_t{0x5a5a};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &unchanged)
                .outcome,
            NALLOC_SMALL_SLAB_INVALID);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            old_anchor.value);

  std::uintptr_t replacement_object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &replacement_object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id replacement =
      nalloc_small_slabs_page(&slabs_, size_class);
  EXPECT_NE(replacement.value, old_anchor.value);

  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const std::uintptr_t dense_return = old_objects.back();
  ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                  dense_return));
  std::vector<std::uintptr_t> replacement_objects{replacement_object};
  for (;;) {
    std::uintptr_t object = 0U;
    if (!nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      break;
    }
    replacement_objects.push_back(object);
  }
  std::uintptr_t reselected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reselected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(reselected, dense_return);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            old_anchor.value);

  for (const std::uintptr_t object : old_objects) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  for (const std::uintptr_t object : replacement_objects) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  EXPECT_TRUE(nalloc_small_slab_retire_empty(&arena_, &layout_, size_class,
                                             replacement));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, TransitionsMaintainCompleteReuseQueue) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::vector<std::uintptr_t>> objects(3U);
  nalloc_page_id anchors[3]{nalloc_page_id_invalid(), nalloc_page_id_invalid(),
                            nalloc_page_id_invalid()};
  for (std::size_t slab = 0U; slab < objects.size(); ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[slab].push_back(object);
    anchors[slab] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[slab].push_back(object);
    }
  }

  nalloc_small_slabs_return_local(&slabs_, &layout_, size_class, anchors[0],
                                  objects[0].back());
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);
  ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                  objects[1].back()));
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);
  const std::uint64_t class_bit = UINT64_C(1) << size_class.value;
  EXPECT_NE(slabs_.policy_word & class_bit, 0U);

  std::uintptr_t first_address = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &first_address)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(first_address, objects[0].back());
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[2].value);
  EXPECT_EQ(slabs_.policy_word & class_bit, 0U);

  std::uintptr_t second_address = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &second_address)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(second_address, objects[1].back());
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[1].value);
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[0].value);
  EXPECT_EQ(slabs_.policy_word & class_bit, 0U);

  for (const auto &slab_objects : objects) {
    for (const std::uintptr_t object : slab_objects) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform, ReturnedOccupancyReordersCompleteQueue) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 4U> anchors{};
  std::array<std::vector<std::uintptr_t>, 4U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }
  for (std::size_t index = 0U; index < 3U; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[index].back()));
  }

  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  ASSERT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  ASSERT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[3].value);

  ASSERT_TRUE(nalloc_small_slabs_try_return_local(
      &slabs_, &layout_, owner, objects[1][objects[1].size() - 2U]));
  ASSERT_TRUE(nalloc_small_slabs_try_return_local(
      &slabs_, &layout_, owner, objects[1][objects[1].size() - 3U]));
  EXPECT_NE(slabs_.policy_word & (UINT64_C(1) << size_class.value), 0U);

  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[2].value);
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[1].value);
  EXPECT_TRUE(
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &selected));
  EXPECT_TRUE(
      nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &selected));

  for (const auto &slab_objects : objects) {
    for (const std::uintptr_t object : slab_objects) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform, RetiringInteriorQueuedSlabUnlinksDirectly) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 4U> anchors{};
  std::array<std::vector<std::uintptr_t>, 4U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }
  for (std::size_t index = 0U; index < 3U; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[index].back()));
  }
  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  ASSERT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  ASSERT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[3].value);

  for (std::size_t index = 0U; index + 1U < objects[2].size(); ++index) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, objects[2][index]));
  }
  ASSERT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, anchors[2]));
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[3].value);
  EXPECT_EQ(slabs_.policy_word & (UINT64_C(1) << size_class.value), 0U);

  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[1].value);

  for (const std::size_t slab : {0U, 1U, 3U}) {
    for (const std::uintptr_t object : objects[slab]) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchors[slab]));
  }
}

TEST_F(SmallSlabsPlatform, RetiringSlabPreservesRemotePollPage) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const nalloc_owner_token peer = nalloc_owner_token_make(owner_value + 1U);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }

  for (const std::uintptr_t object : objects[2]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  ASSERT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, anchors[2]));
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);

  ASSERT_TRUE(
      nalloc_small_slab_try_return_remote(&layout_, peer, objects[1].front()));
  ASSERT_TRUE(nalloc_small_slabs_poll_remote(
      &slabs_, &arena_, &layout_, size_class,
      nalloc_size_class_record_for(size_class)->slab_pages));
  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(reused, objects[1].front());

  for (const std::uintptr_t object : objects[0]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, reused));
  for (std::size_t index = 1U; index < objects[1].size(); ++index) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, objects[1][index]));
  }
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, anchors[0]));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, CorruptReuseNextIdIsNeverSelected) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }
  for (std::size_t index = 0U; index < 2U; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[index].back()));
  }
  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id tail = reuse_tail(slabs_, arena_, size_class);
  ASSERT_TRUE(nalloc_page_id_is_valid(tail));
  std::uint32_t first_encoded = 0U;
  std::memcpy(&first_encoded,
              nalloc_small_slab_local_record(&layout_, tail)->padding,
              sizeof(first_encoded));
  ASSERT_NE(first_encoded, 0U);
  const nalloc_page_id indexed = nalloc_page_id_make(first_encoded - 1U);
  const std::uint32_t outside_encoded = layout_.geometry.page_count + 1U;
  std::memcpy(nalloc_small_slab_local_record(&layout_, tail)->padding,
              &outside_encoded, sizeof(outside_encoded));

  constexpr std::uintptr_t sentinel = std::uintptr_t{0x3333};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &unchanged)
                .outcome,
            NALLOC_SMALL_SLAB_QUARANTINED);
  EXPECT_EQ(unchanged, sentinel);

  ASSERT_TRUE(nalloc_small_slab_try_allocate_local(&layout_, owner, size_class,
                                                   indexed, &selected));
  std::memcpy(nalloc_small_slab_local_record(&layout_, tail)->padding,
              &first_encoded, sizeof(first_encoded));
  for (const auto &slab_objects : objects) {
    for (const std::uintptr_t object : slab_objects) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform, PrematureReuseCycleIsRejectedBeforeReorder) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }
  for (std::size_t index = 0U; index < 2U; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[index].back()));
  }
  ASSERT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);

  const std::uint32_t cycle_encoded = anchors[0].value + 1U;
  std::memcpy(nalloc_small_slab_local_record(&layout_, anchors[0])->padding,
              &cycle_encoded, sizeof(cycle_encoded));
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x4444};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &unchanged)
                .outcome,
            NALLOC_SMALL_SLAB_QUARANTINED);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);

  const std::uint32_t queue_next = anchors[1].value + 1U;
  std::memcpy(nalloc_small_slab_local_record(&layout_, anchors[0])->padding,
              &queue_next, sizeof(queue_next));
  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(selected, objects[0].back());
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(selected, objects[1].back());

  for (const auto &slab_objects : objects) {
    for (const std::uintptr_t object : slab_objects) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform,
       CorruptQueuedSlabShapeIsRejectedBeforeAnyLinkMutation) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;
  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }
  for (std::size_t index = 0U; index < 2U; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    objects[index].back()));
  }
  ASSERT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);

  std::array<std::uint32_t, 2U> original_links{};
  for (std::size_t index = 0U; index < original_links.size(); ++index) {
    std::memcpy(
        &original_links[index],
        nalloc_small_slab_local_record(&layout_, anchors[index])->padding,
        sizeof(original_links[index]));
  }
  nalloc_local_bitmap *const corrupt =
      nalloc_small_slab_local_record(&layout_, anchors[0]);
  const std::uint16_t original_slot_count = corrupt->slot_count;
  corrupt->slot_count = 0U;

  constexpr std::uintptr_t sentinel = std::uintptr_t{0x5555};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &unchanged)
                .outcome,
            NALLOC_SMALL_SLAB_QUARANTINED);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);
  for (std::size_t index = 0U; index < original_links.size(); ++index) {
    std::uint32_t link = 0U;
    std::memcpy(
        &link,
        nalloc_small_slab_local_record(&layout_, anchors[index])->padding,
        sizeof(link));
    EXPECT_EQ(link, original_links[index]);
  }

  corrupt->slot_count = original_slot_count;
  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(selected, objects[0].back());
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(selected, objects[1].back());

  for (const auto &slab_objects : objects) {
    for (const std::uintptr_t object : slab_objects) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
    }
  }
  for (const nalloc_page_id anchor : anchors) {
    EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(
        &slabs_, &arena_, &layout_, size_class, anchor));
  }
}

TEST_F(SmallSlabsPlatform, ReuseQueueBuildsAtProductionCeiling) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const nalloc_size_class_record *const record =
      nalloc_size_class_record_for(size_class);
  ASSERT_EQ(record->slab_pages, 1U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  for (std::uint8_t entry = 1U; entry < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++entry) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                  &arena_, nalloc_test_chunk_claim_directory(),
                  nalloc_test_chunk_claim_groups(), group_count, &layout_,
                  backend_, 0U, entry, group_count, &chunk)
                  .outcome,
              NALLOC_PAGE_ARENA_OK);
  }
  constexpr std::size_t slab_count =
      static_cast<std::size_t>(NALLOC_PAGE_ARENA_CHUNK_CAPACITY) *
      NALLOC_CHUNK_PAGES;
  std::vector<std::uintptr_t> returned;
  returned.reserve(slab_count);
  for (std::size_t slab = 0U; slab < slab_count; ++slab) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    }
    returned.push_back(object);
  }
  const nalloc_page_id tail = reuse_tail(slabs_, arena_, size_class);
  ASSERT_TRUE(nalloc_page_id_is_valid(tail));
  std::uint32_t first_encoded = 0U;
  std::memcpy(&first_encoded,
              nalloc_small_slab_local_record(&layout_, tail)->padding,
              sizeof(first_encoded));
  ASSERT_NE(first_encoded, 0U);
  const nalloc_page_id first = nalloc_page_id_make(first_encoded - 1U);
  for (std::size_t slab = 0U; slab + 1U < slab_count; ++slab) {
    nalloc_small_slabs_return_local(
        &slabs_, &layout_, size_class,
        nalloc_page_id_make(static_cast<std::uint32_t>(slab)), returned[slab]);
  }
  const std::uint64_t class_bit = UINT64_C(1) << size_class.value;
  ASSERT_NE(slabs_.policy_word & class_bit, 0U);
  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(selected, returned[first.value]);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value, first.value);
  EXPECT_TRUE(nalloc_page_id_is_valid(reuse_tail(slabs_, arena_, size_class)));
  EXPECT_EQ(slabs_.policy_word & class_bit, 0U);
}

TEST_F(SmallSlabsPlatform, DensityReorderPrefersDenseSlabOverEmptySlab) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::array<nalloc_page_id, 3U> anchors{};
  std::array<std::vector<std::uintptr_t>, 3U> objects;

  for (std::size_t index = 0U; index < anchors.size(); ++index) {
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    objects[index].push_back(object);
    anchors[index] = nalloc_small_slabs_page(&slabs_, size_class);
    while (
        nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
      objects[index].push_back(object);
    }
  }

  ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                  objects[0].back()));
  for (const std::uintptr_t object : objects[1]) {
    ASSERT_TRUE(
        nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner, object));
  }
  ASSERT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[1].value);
  const std::uint64_t class_bit = UINT64_C(1) << size_class.value;
  ASSERT_NE(slabs_.policy_word & class_bit, 0U);

  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            anchors[0].value);
  EXPECT_EQ(selected, objects[0].back());
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, anchors[2].value);
  EXPECT_EQ(slabs_.policy_word & class_bit, 0U);

  ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, selected));
  for (std::size_t index = 0U; index + 1U < objects[0].size(); ++index) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, objects[0][index]));
  }
  for (const std::uintptr_t object : objects[2]) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, anchors[1]));
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, anchors[2]));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, SparseOldSlabDrainsWhileNewSlabReceivesAllocations) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const std::uint16_t slots =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  const std::size_t sparse_returns =
      static_cast<std::size_t>(slots) - policy.dense_min_live + 1U;
  std::vector<std::uintptr_t> old_objects;
  std::uintptr_t object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  old_objects.push_back(object);
  const nalloc_page_id old_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    old_objects.push_back(object);
  }

  std::vector<std::uintptr_t> middle_objects;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  middle_objects.push_back(object);
  const nalloc_page_id middle = nalloc_small_slabs_page(&slabs_, size_class);
  for (std::size_t index = 0U; index < sparse_returns; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(
        &slabs_, &layout_, owner,
        old_objects[old_objects.size() - 1U - index]));
  }
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    middle_objects.push_back(object);
  }

  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  const nalloc_page_id newest = nalloc_small_slabs_page(&slabs_, size_class);
  EXPECT_NE(newest.value, old_anchor.value);
  EXPECT_NE(newest.value, middle.value);

  for (std::size_t index = 0U; index < old_objects.size() - sparse_returns;
       ++index) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner,
                                                   old_objects[index]));
  }
  for (const std::uintptr_t middle_object : middle_objects) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, middle_object));
  }
  ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, old_anchor));
  EXPECT_EQ(reuse_tail(slabs_, arena_, size_class).value, middle.value);
  EXPECT_TRUE(nalloc_small_slabs_retire_known_empty(&slabs_, &arena_, &layout_,
                                                    size_class, middle));
  EXPECT_FALSE(nalloc_page_id_is_valid(reuse_tail(slabs_, arena_, size_class)));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, EmptyOldSlabIsReusedBeforeCreatingAnother) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::uintptr_t> old_objects;
  std::uintptr_t object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  old_objects.push_back(object);
  const nalloc_page_id old_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    old_objects.push_back(object);
  }

  std::vector<std::uintptr_t> newer_objects;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  newer_objects.push_back(object);
  const nalloc_page_id newer = nalloc_small_slabs_page(&slabs_, size_class);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    newer_objects.push_back(object);
  }
  for (const std::uintptr_t old_object : old_objects) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                    old_object));
  }

  std::uintptr_t reused = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             nullptr, size_class, 0U, &policy,
                                             &reused)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            old_anchor.value);
  EXPECT_NE(std::find(old_objects.begin(), old_objects.end(), reused),
            old_objects.end());

  ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, reused));
  for (const std::uintptr_t newer_object : newer_objects) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, newer_object));
  }
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, newer));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, SparseFallbackRequiresPolicyAndArenaExhaustion) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  nalloc_small_slab_density_policy fallback = policy;
  fallback.allow_sparse_fallback = true;
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const std::uint16_t slots =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  const std::size_t sparse_returns =
      static_cast<std::size_t>(slots) - policy.dense_min_live + 1U;

  std::vector<std::uintptr_t> old_objects;
  std::uintptr_t object = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  old_objects.push_back(object);
  const nalloc_page_id old_anchor =
      nalloc_small_slabs_page(&slabs_, size_class);
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    old_objects.push_back(object);
  }

  std::vector<std::uintptr_t> slab_objects;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &object)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  slab_objects.push_back(object);
  const nalloc_page_id slab = nalloc_small_slabs_page(&slabs_, size_class);
  for (std::size_t index = 0U; index < sparse_returns; ++index) {
    ASSERT_TRUE(nalloc_small_slabs_try_return_local(
        &slabs_, &layout_, owner,
        old_objects[old_objects.size() - 1U - index]));
  }
  while (nalloc_small_slabs_allocate(&slabs_, &layout_, size_class, &object)) {
    slab_objects.push_back(object);
  }

  std::vector<nalloc_page_id> reserved;
  nalloc_page_id page = nalloc_page_id_invalid();
  while (nalloc_page_arena_allocate_range(&arena_, &layout_, 0U, 1U, &page)) {
    reserved.push_back(page);
  }
  constexpr std::uintptr_t sentinel = std::uintptr_t{0x9292};
  std::uintptr_t unchanged = sentinel;
  EXPECT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U, &policy,
                                             &unchanged)
                .outcome,
            NALLOC_SMALL_SLAB_NO_CAPACITY);
  EXPECT_EQ(unchanged, sentinel);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value, slab.value);

  std::uintptr_t selected = 0U;
  ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                             backend_, size_class, 0U,
                                             &fallback, &selected)
                .outcome,
            NALLOC_SMALL_SLAB_OK);
  EXPECT_EQ(nalloc_small_slabs_page(&slabs_, size_class).value,
            old_anchor.value);

  for (std::size_t index = 0U; index < old_objects.size() - sparse_returns;
       ++index) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner,
                                                   old_objects[index]));
  }
  ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, selected));
  for (const std::uintptr_t slab_object : slab_objects) {
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, slab_object));
  }
  for (const nalloc_page_id reserved_page : reserved) {
    ASSERT_TRUE(nalloc_page_arena_try_release_range(&arena_, &layout_,
                                                    reserved_page, 1U));
  }
  EXPECT_TRUE(
      nalloc_small_slab_retire_empty(&arena_, &layout_, size_class, slab));
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

TEST_F(SmallSlabsPlatform, DensityScanMatchesIndependentOccupancyModel) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(3U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  const std::uint16_t slots =
      nalloc_size_class_slot_count(nalloc_size_class_record_for(size_class));
  struct ModeledSlab {
    nalloc_page_id anchor;
    std::vector<std::uintptr_t> live;
    std::uint16_t available;
  };
  std::vector<ModeledSlab> slabs;
  slabs.reserve(32U);
  std::uint32_t random = UINT32_C(0x6b43a9d1);
  for (std::size_t index = 0U; index < 32U; ++index) {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    ModeledSlab slab{nalloc_page_id_invalid(),
                     {},
                     static_cast<std::uint16_t>(random % (slots + 1U))};
    ASSERT_EQ(nalloc_small_slab_create(&arena_, &layout_, backend_, size_class,
                                       0U, &slab.anchor)
                  .outcome,
              NALLOC_SMALL_SLAB_OK);
    slab.live.reserve(slots - slab.available);
    for (std::uint16_t live = 0U; live < slots - slab.available; ++live) {
      std::uintptr_t address = 0U;
      ASSERT_TRUE(nalloc_small_slab_try_allocate_local(
          &layout_, owner, size_class, slab.anchor, &address));
      slab.live.push_back(address);
    }
    slabs.push_back(std::move(slab));
  }

  nalloc_small_slabs_density expected{nalloc_page_id_invalid(),
                                      nalloc_page_id_invalid(),
                                      nalloc_page_id_invalid(),
                                      UINT16_MAX,
                                      UINT16_MAX,
                                      0U,
                                      0U,
                                      0U,
                                      0U};
  for (const ModeledSlab &slab : slabs) {
    const nalloc_small_slab_density_category category =
        nalloc_small_slab_density_try_classify(&policy, slots, slab.available);
    if (category == NALLOC_SMALL_SLAB_DENSITY_DENSE &&
        slab.available < expected.dense_available) {
      expected.dense = slab.anchor;
      expected.dense_available = slab.available;
    } else if (category == NALLOC_SMALL_SLAB_DENSITY_SPARSE &&
               slab.available < expected.sparse_available) {
      expected.sparse = slab.anchor;
      expected.sparse_available = slab.available;
    } else if (category == NALLOC_SMALL_SLAB_DENSITY_EMPTY &&
               !nalloc_page_id_is_valid(expected.empty)) {
      expected.empty = slab.anchor;
    }
    if (category == NALLOC_SMALL_SLAB_DENSITY_DENSE) {
      ++expected.dense_count;
    } else if (category == NALLOC_SMALL_SLAB_DENSITY_SPARSE) {
      ++expected.sparse_count;
    } else if (category == NALLOC_SMALL_SLAB_DENSITY_EMPTY) {
      ++expected.empty_count;
    }
  }

  nalloc_small_slabs_density actual{};
  ASSERT_TRUE(nalloc_small_slabs_density_scan(&arena_, &layout_, size_class,
                                              nalloc_page_id_invalid(), &policy,
                                              &actual));
  EXPECT_EQ(actual.dense.value, expected.dense.value);
  EXPECT_EQ(actual.empty.value, expected.empty.value);
  EXPECT_EQ(actual.sparse.value, expected.sparse.value);
  EXPECT_EQ(actual.dense_available, expected.dense_available);
  EXPECT_EQ(actual.sparse_available, expected.sparse_available);
  EXPECT_EQ(actual.dense_count, expected.dense_count);
  EXPECT_EQ(actual.empty_count, expected.empty_count);
  EXPECT_EQ(actual.sparse_count, expected.sparse_count);

  nalloc_local_bitmap *const corrupt =
      nalloc_small_slab_local_record(&layout_, slabs.front().anchor);
  const std::uint16_t saved_slot_count = corrupt->slot_count;
  corrupt->slot_count = 0U;
  nalloc_small_slabs_density unchanged{nalloc_page_id_make(1U),
                                       nalloc_page_id_make(2U),
                                       nalloc_page_id_make(3U),
                                       4U,
                                       5U,
                                       6U,
                                       7U,
                                       8U,
                                       0U};
  EXPECT_FALSE(nalloc_small_slabs_density_scan(&arena_, &layout_, size_class,
                                               nalloc_page_id_invalid(),
                                               &policy, &unchanged));
  EXPECT_EQ(unchanged.dense.value, 1U);
  EXPECT_EQ(unchanged.empty.value, 2U);
  EXPECT_EQ(unchanged.sparse.value, 3U);
  EXPECT_EQ(unchanged.dense_available, 4U);
  EXPECT_EQ(unchanged.sparse_available, 5U);
  EXPECT_EQ(unchanged.dense_count, 6U);
  EXPECT_EQ(unchanged.empty_count, 7U);
  EXPECT_EQ(unchanged.sparse_count, 8U);
  corrupt->slot_count = saved_slot_count;

  for (ModeledSlab &slab : slabs) {
    for (const std::uintptr_t address : slab.live) {
      ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, address));
    }
    ASSERT_TRUE(nalloc_small_slab_retire_empty(&arena_, &layout_, size_class,
                                               slab.anchor));
  }
}

TEST_F(SmallSlabsPlatform, EveryClassCanOwnOneSlab) {
  require_arena();
  nalloc_chunk_id second_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                &arena_, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_,
                backend_, 0U, 1U, group_count, &second_chunk)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  nalloc_chunk_id third_chunk = nalloc_chunk_id_invalid();
  ASSERT_EQ(nalloc_page_arena_acquire_chunk(
                &arena_, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_,
                backend_, 0U, 1U, group_count, &third_chunk)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::uintptr_t> objects;
  objects.reserve(NALLOC_SIZE_CLASS_COUNT);
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    const nalloc_small_slab_density_policy policy = density_policy(size_class);
    std::uintptr_t object = 0U;
    ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                               backend_, size_class, 0U,
                                               &policy, &object)
                  .outcome,
              NALLOC_SMALL_SLAB_OK)
        << "class " << static_cast<unsigned int>(value);
    objects.push_back(object);
  }
  EXPECT_TRUE(nalloc_small_slabs_is_canonical(&slabs_, &layout_));
  for (std::uint8_t value = 0U; value < NALLOC_SIZE_CLASS_COUNT; ++value) {
    const nalloc_class_id size_class = nalloc_class_id_make(value);
    ASSERT_TRUE(
        nalloc_small_slab_try_return_local(&layout_, owner, objects[value]));
    ASSERT_TRUE(nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_,
                                                size_class));
  }
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena_, &layout_));
}

TEST_F(SmallSlabsPlatform, RandomSingleClassOperationsMatchLiveSetModel) {
  require_arena();
  const nalloc_class_id size_class = nalloc_class_id_make(0U);
  const nalloc_small_slab_density_policy policy = density_policy(size_class);
  const nalloc_owner_token owner = nalloc_owner_token_make(owner_value);
  std::vector<std::uintptr_t> live;
  std::vector<nalloc_page_id> anchors;
  std::uint32_t random = UINT32_C(0x81f02d4b);
  auto next_random = [&random]() {
    random ^= random << 13U;
    random ^= random >> 17U;
    random ^= random << 5U;
    return random;
  };

  for (std::size_t step = 0U; step < 5000U; ++step) {
    const bool allocate = live.empty() || (next_random() & 3U) != 0U;
    if (allocate) {
      std::uintptr_t object = 0U;
      if (!nalloc_small_slabs_allocate(&slabs_, &layout_, size_class,
                                       &object)) {
        ASSERT_EQ(nalloc_small_slabs_allocate_slow(&slabs_, &arena_, &layout_,
                                                   backend_, size_class, 0U,
                                                   &policy, &object)
                      .outcome,
                  NALLOC_SMALL_SLAB_OK);
        const nalloc_page_id selected =
            nalloc_small_slabs_page(&slabs_, size_class);
        const auto known = std::find_if(anchors.begin(), anchors.end(),
                                        [selected](nalloc_page_id anchor) {
                                          return anchor.value == selected.value;
                                        });
        if (known == anchors.end()) {
          anchors.push_back(selected);
        }
      }
      EXPECT_EQ(std::find(live.begin(), live.end(), object), live.end());
      live.push_back(object);
    } else {
      const std::size_t index = next_random() % live.size();
      ASSERT_TRUE(nalloc_small_slabs_try_return_local(&slabs_, &layout_, owner,
                                                      live[index]));
      live[index] = live.back();
      live.pop_back();
    }
  }

  for (const std::uintptr_t object : live) {
    ASSERT_TRUE(nalloc_small_slab_try_return_local(&layout_, owner, object));
  }
  const nalloc_page_id slab = nalloc_small_slabs_page(&slabs_, size_class);
  for (const nalloc_page_id anchor : anchors) {
    if (anchor.value != slab.value) {
      ASSERT_TRUE(nalloc_small_slab_retire_empty(&arena_, &layout_, size_class,
                                                 anchor));
    }
  }
  EXPECT_TRUE(
      nalloc_small_slabs_retire_empty(&slabs_, &arena_, &layout_, size_class));
}

} // namespace
