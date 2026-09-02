#ifndef NALLOC_TESTS_EXTENT_RECLAIM_VM_H
#define NALLOC_TESTS_EXTENT_RECLAIM_VM_H

#include <cstddef>
#include <cstdint>

#include "nalloc/internal/vm.h"

namespace nalloc_test {

struct ExtentReclaimVm {
  const nalloc_vm_backend *platform;
  nalloc_vm_status decommit_status{NALLOC_VM_OK};
  nalloc_vm_status huge_advice_status{NALLOC_VM_OK};
  std::uint32_t decommit_calls{};
  std::uintptr_t decommit_address{};
  std::size_t decommit_bytes{};
  std::uint32_t huge_advice_calls{};
  std::uintptr_t huge_advice_address{};
  std::size_t huge_advice_bytes{};
  nalloc_vm_huge_page_mode huge_advice_mode{};
};

inline nalloc_vm_status extent_reclaim_query(void *opaque,
                                            nalloc_vm_info *info) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_query(vm.platform, info);
}

inline nalloc_vm_status extent_reclaim_reserve(void *opaque, std::size_t bytes,
                                              std::size_t alignment,
                                              nalloc_vm_region *region) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_reserve(vm.platform, bytes, alignment, region);
}

inline nalloc_vm_status
extent_reclaim_commit(void *opaque, std::uintptr_t address, std::size_t bytes) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_commit(vm.platform, address, bytes);
}

inline nalloc_vm_status extent_reclaim_decommit(void *opaque,
                                               std::uintptr_t address,
                                               std::size_t bytes) {
  auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  ++vm.decommit_calls;
  vm.decommit_address = address;
  vm.decommit_bytes = bytes;
  return vm.decommit_status == NALLOC_VM_OK
             ? nalloc_vm_decommit(vm.platform, address, bytes)
             : vm.decommit_status;
}

inline nalloc_vm_status
extent_reclaim_discard(void *opaque, std::uintptr_t address, std::size_t bytes) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_discard(vm.platform, address, bytes);
}

inline nalloc_vm_status extent_reclaim_protect(void *opaque,
                                              std::uintptr_t address,
                                              std::size_t bytes,
                                              nalloc_vm_access access) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_protect(vm.platform, address, bytes, access);
}

inline nalloc_vm_status extent_reclaim_release(void *opaque,
                                              nalloc_vm_region region) {
  const auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  return nalloc_vm_release(vm.platform, &region);
}

inline nalloc_vm_status
extent_reclaim_advise_huge(void *opaque, std::uintptr_t address,
                          std::size_t bytes, nalloc_vm_huge_page_mode mode) {
  auto &vm = *static_cast<ExtentReclaimVm *>(opaque);
  ++vm.huge_advice_calls;
  vm.huge_advice_address = address;
  vm.huge_advice_bytes = bytes;
  vm.huge_advice_mode = mode;
  return vm.huge_advice_status == NALLOC_VM_OK
             ? nalloc_vm_advise_huge(vm.platform, address, bytes, mode)
             : vm.huge_advice_status;
}

inline nalloc_vm_backend extent_reclaim_backend(ExtentReclaimVm &vm) {
  return {&vm,
          extent_reclaim_query,
          extent_reclaim_reserve,
          extent_reclaim_commit,
          extent_reclaim_decommit,
          extent_reclaim_discard,
          extent_reclaim_protect,
          extent_reclaim_release,
          extent_reclaim_advise_huge};
}

} // namespace nalloc_test

#endif
