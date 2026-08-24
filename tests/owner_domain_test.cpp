#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>

#include "nalloc/internal/owner_domain.h"
#include "nalloc/internal/registry_plane.h"

namespace {

constexpr std::uint32_t domain_group_count = 8U;
constexpr std::uint16_t domain_first_slot = 128U;

class OwnerDomainPlatform : public ::testing::Test {
protected:
  void SetUp() override {
    backend_ = nalloc_vm_platform_backend();
    if (backend_ != nullptr) {
      status_ = nalloc_geometry_layout_bootstrap(backend_, NALLOC_GEOMETRY_G1,
                                                 &layout_);
    }
  }

  void TearDown() override {
    if (nalloc_node_pool_has_reservation(&pool_)) {
      EXPECT_EQ(nalloc_node_pool_release(backend_, &pool_), NALLOC_VM_OK);
    }
    if (nalloc_geometry_layout_has_reservations(&layout_)) {
      EXPECT_EQ(nalloc_geometry_layout_release(backend_, &layout_),
                NALLOC_VM_OK);
    }
  }

  void bootstrap(std::uint16_t slot_count) {
    if (status_ != NALLOC_VM_OK) {
      GTEST_SKIP() << "platform could not reserve guarded G1 geometry";
    }
    const nalloc_node_pool_result result = nalloc_node_pool_bootstrap(
        backend_, &layout_,
        {0U, domain_group_count, domain_first_slot, slot_count}, &pool_);
    ASSERT_EQ(result.outcome, NALLOC_NODE_POOL_BOOTSTRAP_READY);
  }

  nalloc_owner_registry_record *record_for(nalloc_owner_token token) {
    nalloc_owner_registry_record *record = nullptr;
    EXPECT_TRUE(nalloc_registry_plane_resolve_token(&layout_, token, &record));
    return record;
  }

  const nalloc_vm_backend *backend_{};
  nalloc_vm_status status_{NALLOC_VM_UNSUPPORTED};
  nalloc_geometry_layout layout_{};
  nalloc_node_pool pool_{};
};

TEST_F(OwnerDomainPlatform, RegistersClosesAndReusesOneCompactDomain) {
  bootstrap(1U);
  nalloc_owner_domain domain{};
  EXPECT_EQ(sizeof(domain), NALLOC_OWNER_DOMAIN_BYTES);
  EXPECT_EQ(alignof(nalloc_owner_domain), alignof(nalloc_page_arena));
  EXPECT_TRUE(nalloc_owner_domain_is_canonical(&domain, &pool_, &layout_));
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&domain));

  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  EXPECT_TRUE(nalloc_owner_domain_is_registered(&domain));
  EXPECT_TRUE(nalloc_owner_domain_is_canonical(&domain, &pool_, &layout_));
  EXPECT_EQ(domain.arena.chunk_count, 0U);
  std::uint16_t first_slot = 0U;
  std::uint32_t first_generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(
      domain.arena.owner, &first_slot, &first_generation));
  EXPECT_EQ(first_slot, domain_first_slot);
  EXPECT_EQ(first_generation, 1U);

  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  EXPECT_FALSE(nalloc_owner_domain_is_registered(&domain));
  EXPECT_TRUE(nalloc_owner_domain_is_canonical(&domain, &pool_, &layout_));

  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  std::uint16_t second_slot = 0U;
  std::uint32_t second_generation = 0U;
  ASSERT_TRUE(nalloc_owner_registry_token_decode(
      domain.arena.owner, &second_slot, &second_generation));
  EXPECT_EQ(second_slot, first_slot);
  EXPECT_EQ(second_generation, first_generation + 1U);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_OK);
}

TEST_F(OwnerDomainPlatform, PreservesOutputsWhenTheOnlySlotIsUnavailable) {
  bootstrap(1U);
  nalloc_owner_domain first{};
  nalloc_owner_domain second{};
  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &first),
            NALLOC_OWNER_DOMAIN_OK);
  const nalloc_owner_domain unchanged = second;

  EXPECT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &second),
            NALLOC_OWNER_DOMAIN_UNAVAILABLE);
  EXPECT_EQ(std::memcmp(&second, &unchanged, sizeof(second)), 0);
  EXPECT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &first),
            NALLOC_OWNER_DOMAIN_INVALID);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &first),
            NALLOC_OWNER_DOMAIN_OK);
}

TEST_F(OwnerDomainPlatform, CloseNeverWaitsForAPausedPublisher) {
  bootstrap(1U);
  nalloc_owner_domain domain{};
  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  const nalloc_owner_token token = domain.arena.owner;
  nalloc_owner_registry_record *const record = record_for(token);
  ASSERT_NE(record, nullptr);
  ASSERT_EQ(nalloc_owner_registry_publisher_acquire(record, token),
            NALLOC_OWNER_REGISTRY_OK);

  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_PENDING);
  EXPECT_TRUE(nalloc_owner_domain_is_registered(&domain));
  EXPECT_TRUE(nalloc_owner_domain_is_canonical(&domain, &pool_, &layout_));
  nalloc_owner_domain blocked{};
  EXPECT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &blocked),
            NALLOC_OWNER_DOMAIN_UNAVAILABLE);

  ASSERT_EQ(nalloc_owner_registry_publisher_release(record, token),
            NALLOC_OWNER_REGISTRY_OK);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  EXPECT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &blocked),
            NALLOC_OWNER_DOMAIN_OK);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &blocked),
            NALLOC_OWNER_DOMAIN_OK);
}

TEST_F(OwnerDomainPlatform, RejectsCloseUntilEveryOwnedChunkIsRetired) {
  bootstrap(1U);
  nalloc_node_pool_components components{};
  ASSERT_TRUE(nalloc_node_pool_resolve(&pool_, &layout_, &components));
  nalloc_owner_domain domain{};
  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_OK);

  nalloc_chunk_id chunk = nalloc_chunk_id_invalid();
  const nalloc_page_arena_result acquired = nalloc_page_arena_acquire_chunk(
      &domain.arena, components.claim_directory, components.claim_groups,
      components.group_count, &layout_, backend_, 0U, 0U,
      components.group_count, &chunk);
  ASSERT_EQ(acquired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_TRUE(nalloc_chunk_id_is_valid(chunk));
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_NOT_EMPTY);

  const nalloc_page_arena_result retired = nalloc_page_arena_retire_empty(
      &domain.arena, 0U, components.claim_directory, components.claim_groups,
      components.group_count, &layout_);
  ASSERT_EQ(retired.outcome, NALLOC_PAGE_ARENA_OK);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_OK);
}

TEST_F(OwnerDomainPlatform, ConcurrentRegistrationClaimsEverySlotExactlyOnce) {
  constexpr std::uint16_t slot_count = 64U;
  constexpr std::size_t thread_count = 8U;
  bootstrap(slot_count);
  std::array<nalloc_owner_domain, slot_count> domains{};
  std::array<std::thread, thread_count> threads;
  std::atomic<unsigned int> failures{0U};

  for (std::size_t thread = 0U; thread < thread_count; ++thread) {
    threads[thread] = std::thread([&, thread] {
      constexpr std::size_t per_thread = slot_count / thread_count;
      for (std::size_t offset = 0U; offset < per_thread; ++offset) {
        const std::size_t index = thread * per_thread + offset;
        nalloc_owner_domain_result result = NALLOC_OWNER_DOMAIN_UNAVAILABLE;
        for (std::uint16_t attempt = 0U;
             attempt < slot_count && result == NALLOC_OWNER_DOMAIN_UNAVAILABLE;
             ++attempt) {
          result = nalloc_owner_domain_register(
              &pool_, &layout_,
              static_cast<std::uint16_t>((index + attempt) % slot_count),
              &domains[index]);
        }
        if (result != NALLOC_OWNER_DOMAIN_OK) {
          failures.fetch_add(1U, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  ASSERT_EQ(failures.load(std::memory_order_relaxed), 0U);

  std::array<bool, slot_count> seen{};
  for (auto &domain : domains) {
    std::uint16_t slot = 0U;
    std::uint32_t generation = 0U;
    ASSERT_TRUE(nalloc_owner_registry_token_decode(domain.arena.owner, &slot,
                                                   &generation));
    ASSERT_GE(slot, domain_first_slot);
    const std::uint16_t local =
        static_cast<std::uint16_t>(slot - domain_first_slot);
    ASSERT_LT(local, slot_count);
    EXPECT_FALSE(seen[local]);
    seen[local] = true;
    EXPECT_EQ(generation, 1U);
  }
  for (auto &domain : domains) {
    EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
              NALLOC_OWNER_DOMAIN_OK);
  }
}

TEST_F(OwnerDomainPlatform, RejectsInvalidAndCorruptOwnerLocalState) {
  bootstrap(1U);
  nalloc_owner_domain domain{};
  EXPECT_FALSE(nalloc_owner_domain_initialize(nullptr));
  EXPECT_EQ(nalloc_owner_domain_register(nullptr, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_INVALID);
  EXPECT_EQ(nalloc_owner_domain_register(&pool_, nullptr, 0U, &domain),
            NALLOC_OWNER_DOMAIN_INVALID);
  EXPECT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 1U, &domain),
            NALLOC_OWNER_DOMAIN_INVALID);
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_INVALID);

  ASSERT_EQ(nalloc_owner_domain_register(&pool_, &layout_, 0U, &domain),
            NALLOC_OWNER_DOMAIN_OK);
  domain.arena.padding[0] = 1U;
  EXPECT_FALSE(nalloc_owner_domain_is_canonical(&domain, &pool_, &layout_));
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_INVALID);
  domain.arena.padding[0] = 0U;
  EXPECT_EQ(nalloc_owner_domain_close(&pool_, &layout_, &domain),
            NALLOC_OWNER_DOMAIN_OK);
}

} // namespace
