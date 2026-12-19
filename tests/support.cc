//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "support.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__FreeBSD__)
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#endif

size_t page_size() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }

// Pages of [pointer, pointer + bytes) that are resident.
size_t resident(const void *pointer, size_t bytes) {
  size_t page = page_size();
  uintptr_t begin = reinterpret_cast<uintptr_t>(pointer) & ~(page - 1);
  size_t length =
      (reinterpret_cast<uintptr_t>(pointer) + bytes - begin + page - 1) &
      ~(page - 1);
#ifdef __linux__
  std::vector<unsigned char> vec(length / page);
#else
  std::vector<char> vec(length / page); // the BSDs' mincore takes char
#endif
  NTEST_CHECK_EQ(mincore(reinterpret_cast<void *>(begin), length, vec.data()),
                 0);
  return static_cast<size_t>(
      std::count_if(vec.begin(), vec.end(), [](auto c) { return c & 1; }));
}

// The kernel's flags for the mapping that holds an address: "hg" when it asks
// for huge pages, "nh" when it refuses them.
std::string page_flags(const void *address) {
  std::ifstream smaps("/proc/self/smaps");
  auto at = reinterpret_cast<uintptr_t>(address);
  bool inside = false;
  for (std::string line; std::getline(smaps, line);) {
    uintptr_t low = 0, high = 0;
    if (std::sscanf(line.c_str(), "%lx-%lx ", &low, &high) == 2) {
      inside = low <= at && at < high;
    } else if (inside && line.rfind("VmFlags:", 0) == 0) {
      return line;
    }
  }
  return "";
}

// The process's resident memory, or with mapped its address space, in KiB; -1
// if it cannot be read.
long process_kib(bool mapped) {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) {
    return -1;
  }
  return static_cast<long>((mapped ? info.virtual_size : info.resident_size) /
                           1024);
#elif defined(__FreeBSD__)
  int name[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
  kinfo_proc info;
  size_t length = sizeof(info);
  if (sysctl(name, 4, &info, &length, nullptr, 0) != 0) {
    return -1;
  }
  return mapped ? static_cast<long>(info.ki_size / 1024)
                : static_cast<long>(info.ki_rssize) * (getpagesize() / 1024);
#else
  long size = -1, resident = -1;
  FILE *file = fopen("/proc/self/statm", "r");
  if (file == nullptr) {
    return -1;
  }
  if (fscanf(file, "%ld %ld", &size, &resident) != 2) {
    size = resident = -1;
  }
  fclose(file);
  long pages = mapped ? size : resident;
  return pages < 0 ? -1 : pages * (sysconf(_SC_PAGESIZE) / 1024);
#endif
}
