#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "nalloc/internal/chunk_lifecycle.h"
#include "nalloc/internal/geometry_bootstrap.h"
#include "nalloc/internal/metadata_plane.h"
#include "nalloc/internal/page_arena.h"
#include "test-support/chunk_claim_groups.h"

namespace {

constexpr std::uint32_t group_count = 4U;

struct BlockingInitializer {
  std::atomic_bool entered{false};
  std::atomic_bool proceed{false};
};

struct ModelRun {
  nalloc_page_id page;
  std::uint16_t count;
  std::uint8_t entry;
  std::uint16_t local;
};

std::uint32_t random_next(std::uint32_t &state) {
  state ^= state << 13U;
  state ^= state >> 17U;
  state ^= state << 5U;
  return state;
}

// Model indices/counts deliberately mirror production domain widths.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool model_allocate(
    std::array<std::array<bool, NALLOC_CHUNK_PAGES>, 3U> &available,
    const std::array<nalloc_chunk_id, 3U> &chunks, std::uint8_t start_entry,
    std::uint16_t count, ModelRun *run) {
  for (std::size_t offset = 0U; offset < available.size(); ++offset) {
    const std::uint8_t entry =
        static_cast<std::uint8_t>((start_entry + offset) % available.size());
    std::uint16_t length = 0U;
    for (std::uint16_t page = 0U; page < NALLOC_CHUNK_PAGES; ++page) {
      length =
          available[entry][page] ? static_cast<std::uint16_t>(length + 1U) : 0U;
      if (length == count) {
        const std::uint16_t first =
            static_cast<std::uint16_t>(page + 1U - count);
        for (std::uint16_t local = first;
             local < static_cast<std::uint16_t>(first + count); ++local) {
          available[entry][local] = false;
        }
        *run = {nalloc_page_id_make(
                    (chunks[entry].value << NALLOC_CHUNK_PAGE_SHIFT) + first),
                count, entry, first};
        return true;
      }
    }
  }
  return false;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status initialize_lifecycle_blocking(void *context,
                                               std::uintptr_t address,
                                               std::size_t bytes) {
  auto &state = *static_cast<BlockingInitializer *>(context);
  state.entered.store(true, std::memory_order_release);
  while (!state.proceed.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }
  // NOLINTBEGIN(performance-no-int-to-ptr)
  return nalloc_chunk_lifecycle_array_initialize(
             reinterpret_cast<nalloc_chunk_lifecycle_record *>(address),
             bytes / NALLOC_CHUNK_LIFECYCLE_RECORD_BYTES)
             ? NALLOC_VM_OK
             : NALLOC_VM_UNSUPPORTED;
  // NOLINTEND(performance-no-int-to-ptr)
}

bool reset_claim_plane() {
  for (std::uint32_t group = 0U; group < group_count; ++group) {
    if (!nalloc_test_chunk_claim_group_reset(
            group, nalloc_chunk_id_make(group * NALLOC_CHUNK_CLAIM_CAPACITY),
            NALLOC_CHUNK_CLAIM_CAPACITY)) {
      return false;
    }
  }
  return nalloc_test_chunk_claim_directory_reset(0U, group_count);
}

class PageArenaPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ == nullptr || !reset_claim_plane()) {
      return;
    }
    status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                               &layout_);
  }

  void TearDown() override {
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void require_layout() {
    if (status_ != NALLOC_VM_OK) {
      GTEST_SKIP() << "platform could not reserve guarded G1 geometry";
    }
  }

  nalloc_page_arena_result acquire(nalloc_page_arena *arena,
                                   nalloc_chunk_id *chunk,
                                   std::uint32_t start_group = 0U,
                                   std::uint16_t start_local = 0U) {
    return nalloc_page_arena_acquire_chunk(
        arena, nalloc_test_chunk_claim_directory(),
        nalloc_test_chunk_claim_groups(), group_count, &layout_, backend_,
        start_group, start_local, group_count, chunk);
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_SYSTEM_ERROR};
  nalloc_geometry_layout layout_{};
};

TEST(PageArena, HasCompactPointerFreeOwnerLocalLayout) {
  EXPECT_EQ(sizeof(nalloc_page_arena_entry), 8U);
  EXPECT_EQ(sizeof(nalloc_page_arena), NALLOC_PAGE_ARENA_BYTES);
  EXPECT_EQ(NALLOC_PAGE_ARENA_BYTES, 80U);
  nalloc_page_arena arena{};
  EXPECT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(17))));
  EXPECT_EQ(arena.chunk_count, 0U);
  EXPECT_FALSE(nalloc_chunk_id_is_valid(arena.entries[0].chunk));
}

TEST_F(PageArenaPlatform,
       AcquiresAllocatesReturnsAndRetiresWithoutPayloadAccess) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(21))));
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  const nalloc_page_arena_result acquired = acquire(&arena, &chunk, 1U, 19U);
  ASSERT_EQ(acquired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(acquired.operation_status, NALLOC_VM_OK);
  EXPECT_EQ(chunk.value, NALLOC_CHUNK_CLAIM_CAPACITY + 19U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(&arena, &layout_, 0U, 7U, &page));
  EXPECT_EQ(nalloc_geometry_chunk_id_unchecked(page).value, chunk.value);
  EXPECT_TRUE(
      nalloc_page_arena_release_run_checked(&arena, &layout_, page, 7U));
  EXPECT_FALSE(
      nalloc_page_arena_release_run_checked(&arena, &layout_, page, 7U));

  const nalloc_page_arena_result retired = nalloc_page_arena_retire_empty(
      &arena, 0U, nalloc_test_chunk_claim_directory(),
      nalloc_test_chunk_claim_groups(), group_count, &layout_);
  EXPECT_EQ(retired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(arena.chunk_count, 0U);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  uintptr_t lifecycle_address = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout_, chunk, &lifecycle_address));
  // NOLINTBEGIN(performance-no-int-to-ptr)
  auto *const lifecycle =
      reinterpret_cast<nalloc_chunk_lifecycle_record *>(lifecycle_address);
  // NOLINTEND(performance-no-int-to-ptr)
  nalloc_chunk_lifecycle_snapshot snapshot{};
  ASSERT_TRUE(nalloc_chunk_lifecycle_snapshot_read(lifecycle, &snapshot));
  EXPECT_EQ(snapshot.state, NALLOC_CHUNK_LIFECYCLE_AVAILABLE);
}

TEST_F(PageArenaPlatform, KeepsAllocationInsideExclusivelyOwnedChunks) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(22))));
  nalloc_chunk_id first = nalloc_chunk_id_invalid();
  nalloc_chunk_id second = nalloc_chunk_id_invalid();
  ASSERT_EQ(acquire(&arena, &first).outcome, NALLOC_PAGE_ARENA_OK);
  ASSERT_EQ(acquire(&arena, &second, 0U, 1U).outcome, NALLOC_PAGE_ARENA_OK);

  nalloc_page_id large = nalloc_page_id_invalid();
  ASSERT_TRUE(
      nalloc_page_arena_allocate_run(&arena, &layout_, 0U, 500U, &large));
  EXPECT_EQ(nalloc_geometry_chunk_id_unchecked(large).value, first.value);
  nalloc_page_id next = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(&arena, &layout_, 0U, 20U, &next));
  EXPECT_EQ(nalloc_geometry_chunk_id_unchecked(next).value, second.value);
  EXPECT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));

  EXPECT_TRUE(
      nalloc_page_arena_release_run_checked(&arena, &layout_, large, 500U));
  EXPECT_TRUE(
      nalloc_page_arena_release_run_checked(&arena, &layout_, next, 20U));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 1U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_OK);
}

TEST_F(PageArenaPlatform, BoundsOwnedCapacityAndRejectsNonemptyRetirement) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(23))));
  for (std::uint8_t index = 0U; index < NALLOC_PAGE_ARENA_CHUNK_CAPACITY;
       ++index) {
    nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
    ASSERT_EQ(acquire(&arena, &chunk, 0U, index).outcome, NALLOC_PAGE_ARENA_OK);
  }
  nalloc_chunk_id extra = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &extra).outcome, NALLOC_PAGE_ARENA_NO_CAPACITY);

  nalloc_page_id page = nalloc_page_id_invalid();
  ASSERT_TRUE(nalloc_page_arena_allocate_run(&arena, &layout_, 0U, 1U, &page));
  EXPECT_EQ(nalloc_page_arena_retire_empty(
                &arena, 0U, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_)
                .outcome,
            NALLOC_PAGE_ARENA_UNAVAILABLE);
  EXPECT_TRUE(
      nalloc_page_arena_release_run_checked(&arena, &layout_, page, 1U));
}

TEST_F(PageArenaPlatform, RejectsIncompleteBackendBeforeConsumingClaim) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(26))));
  nalloc_vm_backend incomplete = *backend_;
  incomplete.commit = nullptr;
  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  EXPECT_EQ(nalloc_page_arena_acquire_chunk(
                &arena, nalloc_test_chunk_claim_directory(),
                nalloc_test_chunk_claim_groups(), group_count, &layout_,
                &incomplete, 0U, 7U, group_count, &chunk)
                .outcome,
            NALLOC_PAGE_ARENA_INVALID);
  EXPECT_EQ(arena.chunk_count, 0U);
  ASSERT_EQ(acquire(&arena, &chunk, 0U, 7U).outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(chunk.value, 7U);
}

TEST_F(PageArenaPlatform,
       SkipsStalledMetadataOwnerAndProgressesOnIndependentPage) {
  require_layout();
  uintptr_t lifecycle_zero = 0U;
  ASSERT_TRUE(nalloc_geometry_layout_lifecycle_record_checked(
      &layout_, nalloc_chunk_id_make(0U), &lifecycle_zero));
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(24))));
  BlockingInitializer blocker{};
  nalloc_metadata_transaction_result blocked_result{};
  std::thread blocked([&] {
    blocked_result = nalloc_metadata_page_ensure(
        &layout_, NALLOC_GEOMETRY_REGION_LIFECYCLE, lifecycle_zero,
        nalloc_owner_token_make(UINT32_C(90)), backend_,
        initialize_lifecycle_blocking, &blocker);
  });
  while (!blocker.entered.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  nalloc_chunk_id skipped = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &skipped, 0U, 1U).outcome,
            NALLOC_PAGE_ARENA_SKIPPED);
  EXPECT_EQ(arena.chunk_count, 0U);

  nalloc_chunk_id independent = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &independent, 2U, 0U).outcome,
            NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(independent.value, 512U);

  blocker.proceed.store(true, std::memory_order_release);
  blocked.join();
  EXPECT_EQ(blocked_result.outcome, NALLOC_METADATA_TRANSACTION_READY);

  nalloc_chunk_id retried = nalloc_chunk_id_invalid();
  EXPECT_EQ(acquire(&arena, &retried, 0U, 1U).outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(retried.value, 1U);
}

TEST_F(PageArenaPlatform, MatchesRandomBoundedOwnerLocalRunModel) {
  require_layout();
  nalloc_page_arena arena{};
  ASSERT_TRUE(nalloc_page_arena_initialize(
      &arena, nalloc_owner_token_make(UINT32_C(25))));
  std::array<nalloc_chunk_id, 3U> chunks{};
  for (std::size_t entry = 0U; entry < chunks.size(); ++entry) {
    ASSERT_EQ(
        acquire(&arena, &chunks[entry], 0U, static_cast<std::uint16_t>(entry))
            .outcome,
        NALLOC_PAGE_ARENA_OK);
  }
  std::array<std::array<bool, NALLOC_CHUNK_PAGES>, 3U> available{};
  for (auto &chunk : available) {
    chunk.fill(true);
  }
  std::vector<ModelRun> live;
  live.reserve(256U);
  std::uint32_t random = UINT32_C(0x7843a2d1);
  for (std::size_t operation = 0U; operation < 20000U; ++operation) {
    const bool allocate =
        live.empty() || (random_next(random) & UINT32_C(3)) != 0U;
    if (allocate) {
      const std::uint8_t start =
          static_cast<std::uint8_t>(random_next(random) % available.size());
      const std::uint16_t count =
          static_cast<std::uint16_t>(1U + random_next(random) % UINT32_C(64));
      ModelRun expected{};
      const bool model =
          model_allocate(available, chunks, start, count, &expected);
      nalloc_page_id page = nalloc_page_id_invalid();
      const bool actual =
          nalloc_page_arena_allocate_run(&arena, &layout_, start, count, &page);
      ASSERT_EQ(actual, model);
      if (actual) {
        EXPECT_EQ(page.value, expected.page.value);
        live.push_back(expected);
      }
    } else {
      const std::size_t selected = random_next(random) % live.size();
      const ModelRun run = live[selected];
      ASSERT_TRUE(nalloc_page_arena_release_run_checked(&arena, &layout_,
                                                        run.page, run.count));
      for (std::uint16_t page = run.local;
           page < static_cast<std::uint16_t>(run.local + run.count); ++page) {
        ASSERT_FALSE(available[run.entry][page]);
        available[run.entry][page] = true;
      }
      live[selected] = live.back();
      live.pop_back();
    }
    ASSERT_TRUE(nalloc_page_arena_is_canonical(&arena, &layout_));
  }
  for (const ModelRun run : live) {
    ASSERT_TRUE(nalloc_page_arena_release_run_checked(&arena, &layout_,
                                                      run.page, run.count));
  }
}

TEST(PageArena, RejectsInvalidOwnerAndOperations) {
  nalloc_page_arena arena{};
  nalloc_geometry_layout layout{};
  EXPECT_FALSE(
      nalloc_page_arena_initialize(&arena, nalloc_owner_token_invalid()));
  EXPECT_FALSE(
      nalloc_page_arena_allocate_run(&arena, &layout, 0U, 1U, nullptr));
  EXPECT_FALSE(nalloc_page_arena_release_run_checked(
      &arena, &layout, nalloc_page_id_invalid(), 1U));
}

} // namespace
