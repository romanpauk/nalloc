#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "nalloc/internal/vm.h"

namespace {

enum class FakePage : std::uint8_t {
  reserved,
  committed,
  read_only,
};

struct FakeVm {
  static constexpr std::size_t page_size = 4096U;
  static constexpr std::uintptr_t base = 0x40000000U;

  std::array<FakePage, 4> pages{};
  nalloc_vm_status injected_status{NALLOC_VM_OK};
  unsigned int query_calls{};
  unsigned int reserve_calls{};
  unsigned int commit_calls{};
  unsigned int decommit_calls{};
  unsigned int discard_calls{};
  unsigned int protect_calls{};
  unsigned int release_calls{};
  unsigned int advise_calls{};
  std::uintptr_t advised_address{};
  std::size_t advised_bytes{};
  nalloc_vm_huge_page_mode advised_mode{UINT8_MAX};
  bool reserved{};
  bool invalid_info{};
};

nalloc_vm_status take_status(FakeVm &fake) {
  const nalloc_vm_status status = fake.injected_status;
  fake.injected_status = NALLOC_VM_OK;
  return status;
}

bool fake_page_range(std::uintptr_t address, std::size_t bytes,
                     std::size_t &first, std::size_t &count) {
  if (address < FakeVm::base || bytes == 0U ||
      (address - FakeVm::base) % FakeVm::page_size != 0U ||
      bytes % FakeVm::page_size != 0U) {
    return false;
  }
  first =
      static_cast<std::size_t>((address - FakeVm::base) / FakeVm::page_size);
  count = bytes / FakeVm::page_size;
  return first <= 4U && count <= 4U - first;
}

nalloc_vm_status fake_query(void *context, nalloc_vm_info *info) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.query_calls;
  const nalloc_vm_status status = take_status(fake);
  if (status == NALLOC_VM_OK) {
    *info = {fake.invalid_info ? 3U : FakeVm::page_size, FakeVm::page_size,
             std::size_t{2U} * 1024U * 1024U,
             NALLOC_VM_CAP_LAZY_DISCARD | NALLOC_VM_CAP_HUGE_PAGE_QUERY |
                 NALLOC_VM_CAP_HUGE_PAGE_ADVISE};
  }
  return status;
}

nalloc_vm_status fake_reserve(void *context, std::size_t bytes,
                              std::size_t alignment, nalloc_vm_region *region) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.reserve_calls;
  const nalloc_vm_status status = take_status(fake);
  if (status != NALLOC_VM_OK) {
    return status;
  }
  if (fake.reserved || bytes != FakeVm::page_size * fake.pages.size() ||
      alignment > FakeVm::base || FakeVm::base % alignment != 0U) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  fake.reserved = true;
  fake.pages.fill(FakePage::reserved);
  *region = {FakeVm::base, bytes};
  return NALLOC_VM_OK;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status fake_change_range(FakeVm &fake, std::uintptr_t address,
                                   std::size_t bytes, FakePage from,
                                   FakePage to) {
  const nalloc_vm_status status = take_status(fake);
  if (status != NALLOC_VM_OK) {
    return status;
  }
  std::size_t first = 0U;
  std::size_t count = 0U;
  if (!fake.reserved || !fake_page_range(address, bytes, first, count)) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  for (std::size_t index = first; index < first + count; ++index) {
    if (fake.pages[index] != from) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
  }
  for (std::size_t index = first; index < first + count; ++index) {
    fake.pages[index] = to;
  }
  return NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status fake_commit(void *context, std::uintptr_t address,
                             std::size_t bytes) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.commit_calls;
  const nalloc_vm_status status = take_status(fake);
  std::size_t first = 0U;
  std::size_t count = 0U;
  if (status != NALLOC_VM_OK || !fake.reserved ||
      !fake_page_range(address, bytes, first, count)) {
    return status != NALLOC_VM_OK ? status : NALLOC_VM_INVALID_ARGUMENT;
  }
  for (std::size_t index = first; index < first + count; ++index) {
    if (fake.pages[index] == FakePage::read_only) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
  }
  for (std::size_t index = first; index < first + count; ++index) {
    fake.pages[index] = FakePage::committed;
  }
  return NALLOC_VM_OK;
}

nalloc_vm_status fake_decommit(void *context, std::uintptr_t address,
                               std::size_t bytes) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.decommit_calls;
  return fake_change_range(fake, address, bytes, FakePage::committed,
                           FakePage::reserved);
}

nalloc_vm_status fake_discard(void *context, std::uintptr_t address,
                              std::size_t bytes) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.discard_calls;
  return fake_change_range(fake, address, bytes, FakePage::committed,
                           FakePage::committed);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status fake_protect(void *context, std::uintptr_t address,
                              std::size_t bytes, nalloc_vm_access access) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.protect_calls;
  if (access == NALLOC_VM_ACCESS_READ) {
    return fake_change_range(fake, address, bytes, FakePage::committed,
                             FakePage::read_only);
  }
  if (access == NALLOC_VM_ACCESS_READ_WRITE) {
    return fake_change_range(fake, address, bytes, FakePage::read_only,
                             FakePage::committed);
  }
  return NALLOC_VM_UNSUPPORTED;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_status fake_release(void *context, nalloc_vm_region region) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.release_calls;
  const nalloc_vm_status status = take_status(fake);
  if (status != NALLOC_VM_OK) {
    return status;
  }
  if (!fake.reserved || region.base != FakeVm::base ||
      region.bytes != FakeVm::page_size * fake.pages.size()) {
    return NALLOC_VM_INVALID_ARGUMENT;
  }
  fake.reserved = false;
  return NALLOC_VM_OK;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
nalloc_vm_status fake_advise_huge(void *context, std::uintptr_t address,
                                  std::size_t bytes,
                                  nalloc_vm_huge_page_mode mode) {
  auto &fake = *static_cast<FakeVm *>(context);
  ++fake.advise_calls;
  const nalloc_vm_status status = take_status(fake);
  std::size_t first = 0U;
  std::size_t count = 0U;
  if (status != NALLOC_VM_OK || !fake.reserved ||
      !fake_page_range(address, bytes, first, count) ||
      (mode != NALLOC_VM_HUGE_PAGE_PREFER &&
       mode != NALLOC_VM_HUGE_PAGE_AVOID)) {
    return status != NALLOC_VM_OK ? status : NALLOC_VM_INVALID_ARGUMENT;
  }
  for (std::size_t index = first; index < first + count; ++index) {
    if (fake.pages[index] == FakePage::reserved) {
      return NALLOC_VM_INVALID_ARGUMENT;
    }
  }
  fake.advised_address = address;
  fake.advised_bytes = bytes;
  fake.advised_mode = mode;
  return NALLOC_VM_OK;
}
// NOLINTEND(bugprone-easily-swappable-parameters)

nalloc_vm_backend make_fake_backend(FakeVm &fake) {
  return {&fake,        fake_query,    fake_reserve,
          fake_commit,  fake_decommit, fake_discard,
          fake_protect, fake_release,  fake_advise_huge};
}

TEST(Vm, ValidatesDispatchWithoutCallingTheBackend) {
  FakeVm fake;
  nalloc_vm_backend backend = make_fake_backend(fake);
  nalloc_vm_region region{123U, 456U};
  EXPECT_EQ(nalloc_vm_reserve(&backend, 0U, FakeVm::page_size, &region),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(nalloc_vm_reserve(&backend, FakeVm::page_size, 3U, &region),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(fake.reserve_calls, 0U);
  EXPECT_EQ(region.base, 123U);
  EXPECT_EQ(region.bytes, 456U);

  EXPECT_EQ(nalloc_vm_commit(&backend, 0U, FakeVm::page_size),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(nalloc_vm_commit(
                &backend, std::numeric_limits<std::uintptr_t>::max() - 1U, 4U),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(nalloc_vm_protect(&backend, FakeVm::base, FakeVm::page_size, 99U),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(nalloc_vm_advise_huge(&backend, FakeVm::base, FakeVm::page_size,
                                  UINT8_MAX),
            NALLOC_VM_INVALID_ARGUMENT);
  EXPECT_EQ(fake.commit_calls, 0U);
  EXPECT_EQ(fake.protect_calls, 0U);
  EXPECT_EQ(fake.advise_calls, 0U);

  nalloc_vm_backend incomplete = backend;
  incomplete.discard = nullptr;
  EXPECT_FALSE(nalloc_vm_backend_is_complete(&incomplete));
  EXPECT_EQ(nalloc_vm_query(&incomplete, nullptr), NALLOC_VM_INVALID_ARGUMENT);

  nalloc_vm_info info{1U, 2U, 3U, 4U};
  fake.injected_status = NALLOC_VM_SYSTEM_ERROR;
  EXPECT_EQ(nalloc_vm_query(&backend, &info), NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(info.page_size, 1U);
  fake.invalid_info = true;
  EXPECT_EQ(nalloc_vm_query(&backend, &info), NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(info.page_size, 1U);
}

TEST(Vm, SelectsOnlyCompleteHugePagesWithoutSignedArithmetic) {
  constexpr std::size_t huge = 2U * std::size_t{1024U} * 1024U;
  nalloc_vm_region interior{17U, 19U};
  EXPECT_TRUE(nalloc_vm_try_huge_page_range(UINT32_C(0x101000), 5U * huge, huge,
                                            &interior));
  EXPECT_EQ(interior.base, UINT32_C(0x200000));
  EXPECT_EQ(interior.bytes, 4U * huge);

  const nalloc_vm_region unchanged = interior;
  EXPECT_FALSE(
      nalloc_vm_try_huge_page_range(UINT32_C(0x101000), huge, huge, &interior));
  EXPECT_EQ(interior.base, unchanged.base);
  EXPECT_EQ(interior.bytes, unchanged.bytes);
  EXPECT_FALSE(nalloc_vm_try_huge_page_range(
      std::numeric_limits<std::uintptr_t>::max() - 4095U, 8192U, huge,
      &interior));
  EXPECT_FALSE(nalloc_vm_try_huge_page_range(1U, huge, 3U, &interior));
  EXPECT_FALSE(nalloc_vm_try_huge_page_range(1U, huge, huge, nullptr));
}

TEST(Vm, InjectedBackendModelsLifecycleAndFailureRollback) {
  FakeVm fake;
  const nalloc_vm_backend backend = make_fake_backend(fake);
  nalloc_vm_info info{};
  ASSERT_EQ(nalloc_vm_query(&backend, &info), NALLOC_VM_OK);
  EXPECT_EQ(info.page_size, FakeVm::page_size);
  EXPECT_NE(info.capabilities & NALLOC_VM_CAP_LAZY_DISCARD, 0U);

  nalloc_vm_region region{};
  ASSERT_EQ(nalloc_vm_reserve(&backend, FakeVm::page_size * fake.pages.size(),
                              FakeVm::page_size, &region),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_commit(&backend, region.base, FakeVm::page_size * 2U),
            NALLOC_VM_OK);
  EXPECT_EQ(fake.pages[0], FakePage::committed);
  EXPECT_EQ(fake.pages[1], FakePage::committed);
  EXPECT_EQ(fake.pages[2], FakePage::reserved);
  ASSERT_EQ(nalloc_vm_commit(&backend, region.base + FakeVm::page_size,
                             FakeVm::page_size * 2U),
            NALLOC_VM_OK);
  EXPECT_EQ(fake.pages[1], FakePage::committed);
  EXPECT_EQ(fake.pages[2], FakePage::committed);

  EXPECT_EQ(nalloc_vm_advise_huge(&backend, region.base, FakeVm::page_size * 2U,
                                  NALLOC_VM_HUGE_PAGE_PREFER),
            NALLOC_VM_OK);
  EXPECT_EQ(fake.advise_calls, 1U);
  EXPECT_EQ(fake.advised_address, region.base);
  EXPECT_EQ(fake.advised_bytes, FakeVm::page_size * 2U);
  EXPECT_EQ(fake.advised_mode, NALLOC_VM_HUGE_PAGE_PREFER);
  fake.injected_status = NALLOC_VM_SYSTEM_ERROR;
  EXPECT_EQ(nalloc_vm_advise_huge(&backend, region.base, FakeVm::page_size * 2U,
                                  NALLOC_VM_HUGE_PAGE_AVOID),
            NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(fake.pages[0], FakePage::committed);

  fake.injected_status = NALLOC_VM_OUT_OF_MEMORY;
  EXPECT_EQ(nalloc_vm_decommit(&backend, region.base, FakeVm::page_size),
            NALLOC_VM_OUT_OF_MEMORY);
  EXPECT_EQ(fake.pages[0], FakePage::committed);

  EXPECT_EQ(nalloc_vm_discard(&backend, region.base, FakeVm::page_size),
            NALLOC_VM_OK);
  EXPECT_EQ(fake.pages[0], FakePage::committed);
  EXPECT_EQ(nalloc_vm_protect(&backend, region.base, FakeVm::page_size,
                              NALLOC_VM_ACCESS_READ),
            NALLOC_VM_OK);
  EXPECT_EQ(nalloc_vm_protect(&backend, region.base, FakeVm::page_size,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(nalloc_vm_decommit(&backend, region.base, FakeVm::page_size * 2U),
            NALLOC_VM_OK);

  fake.injected_status = NALLOC_VM_SYSTEM_ERROR;
  EXPECT_EQ(nalloc_vm_release(&backend, &region), NALLOC_VM_SYSTEM_ERROR);
  EXPECT_EQ(region.base, FakeVm::base);
  ASSERT_EQ(nalloc_vm_release(&backend, &region), NALLOC_VM_OK);
  EXPECT_EQ(region.base, 0U);
  EXPECT_EQ(region.bytes, 0U);
}

TEST(Vm, PlatformBackendReservesCommitsProtectsAndReleases) {
  const nalloc_vm_backend *backend = nalloc_vm_platform_backend();
  ASSERT_TRUE(nalloc_vm_backend_is_complete(backend));
  nalloc_vm_info info{};
  ASSERT_EQ(nalloc_vm_query(backend, &info), NALLOC_VM_OK);
  ASSERT_TRUE(nalloc_size_is_power_of_two(info.page_size));
  ASSERT_GE(info.page_size, 4096U);
  ASSERT_TRUE(nalloc_size_is_power_of_two(info.allocation_granularity));
  ASSERT_GE(info.allocation_granularity, info.page_size);
  if ((info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_QUERY) != 0U) {
    EXPECT_TRUE(nalloc_size_is_power_of_two(info.huge_page_size));
    EXPECT_GT(info.huge_page_size, info.page_size);
  }
  if ((info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_ADVISE) != 0U) {
    EXPECT_NE(info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_QUERY, 0U);
  }

  const std::size_t alignment = info.page_size * 8U;
  nalloc_vm_region region{};
  ASSERT_EQ(nalloc_vm_reserve(backend, info.page_size * 4U, alignment, &region),
            NALLOC_VM_OK);
  ASSERT_NE(region.base, 0U);
  EXPECT_EQ(region.base % alignment, 0U);

  const std::uintptr_t middle = region.base + info.page_size;
  ASSERT_EQ(nalloc_vm_commit(backend, middle, info.page_size * 2U),
            NALLOC_VM_OK);
  // VM tests intentionally cross the integer-address/OS-pointer boundary.
  auto *bytes = reinterpret_cast<volatile std::uint8_t *>( // NOLINT
      middle);
  bytes[0] = 0xa5U;
  bytes[info.page_size] = 0x5aU;
  ASSERT_EQ(nalloc_vm_commit(backend, region.base, region.bytes), NALLOC_VM_OK);
  EXPECT_EQ(bytes[0], 0xa5U);
  EXPECT_EQ(bytes[info.page_size], 0x5aU);

  ASSERT_EQ(nalloc_vm_protect(backend, middle, info.page_size * 2U,
                              NALLOC_VM_ACCESS_READ),
            NALLOC_VM_OK);
  EXPECT_EQ(bytes[0], 0xa5U);
  ASSERT_EQ(nalloc_vm_protect(backend, middle, info.page_size * 2U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend, middle, info.page_size * 2U,
                              NALLOC_VM_ACCESS_NONE),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_protect(backend, middle, info.page_size * 2U,
                              NALLOC_VM_ACCESS_READ_WRITE),
            NALLOC_VM_OK);
  EXPECT_EQ(bytes[0], 0xa5U);

  if ((info.capabilities & NALLOC_VM_CAP_LAZY_DISCARD) != 0U) {
    EXPECT_EQ(nalloc_vm_discard(backend, middle, info.page_size * 2U),
              NALLOC_VM_OK);
  } else {
    EXPECT_EQ(nalloc_vm_discard(backend, middle, info.page_size * 2U),
              NALLOC_VM_UNSUPPORTED);
  }

  ASSERT_EQ(nalloc_vm_decommit(backend, middle, info.page_size * 2U),
            NALLOC_VM_OK);
  ASSERT_EQ(nalloc_vm_commit(backend, middle, info.page_size * 2U),
            NALLOC_VM_OK);
  EXPECT_EQ(bytes[0], 0U);
  EXPECT_EQ(bytes[info.page_size], 0U);
  ASSERT_EQ(nalloc_vm_release(backend, &region), NALLOC_VM_OK);
  EXPECT_EQ(region.base, 0U);
  EXPECT_EQ(region.bytes, 0U);

  if ((info.capabilities & NALLOC_VM_CAP_HUGE_PAGE_ADVISE) != 0U) {
    nalloc_vm_region huge_region{};
    ASSERT_EQ(nalloc_vm_reserve(backend, info.huge_page_size,
                                info.huge_page_size, &huge_region),
              NALLOC_VM_OK);
    ASSERT_EQ(nalloc_vm_commit(backend, huge_region.base, huge_region.bytes),
              NALLOC_VM_OK);
    ASSERT_EQ(nalloc_vm_advise_huge(backend, huge_region.base,
                                    huge_region.bytes,
                                    NALLOC_VM_HUGE_PAGE_PREFER),
              NALLOC_VM_OK);
    ASSERT_EQ(nalloc_vm_advise_huge(backend, huge_region.base,
                                    huge_region.bytes,
                                    NALLOC_VM_HUGE_PAGE_AVOID),
              NALLOC_VM_OK);
    EXPECT_EQ(nalloc_vm_release(backend, &huge_region), NALLOC_VM_OK);
  }
}

} // namespace
