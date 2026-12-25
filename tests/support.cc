//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

#include "support.h"
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <stdint.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <psapi.h>
#else
#include <dlfcn.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__FreeBSD__)
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#endif

#if defined(_WIN32)
size_t page_size() {
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return info.dwPageSize;
}
#else
size_t page_size() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }
#endif

// Pages of [pointer, pointer + bytes) that are resident.
size_t resident(const void *pointer, size_t bytes) {
  size_t page = page_size();
  uintptr_t begin = reinterpret_cast<uintptr_t>(pointer) & ~(page - 1);
  size_t length =
      (reinterpret_cast<uintptr_t>(pointer) + bytes - begin + page - 1) &
      ~(page - 1);
#if defined(_WIN32) // the pages in the working set
  std::vector<PSAPI_WORKING_SET_EX_INFORMATION> pages(length / page);
  for (size_t i = 0; i < pages.size(); ++i) {
    pages[i].VirtualAddress = reinterpret_cast<void *>(begin + i * page);
  }
  NTEST_CHECK(
      QueryWorkingSetEx(GetCurrentProcess(), pages.data(),
                        static_cast<DWORD>(pages.size() * sizeof(pages[0]))));
  return static_cast<size_t>(
      std::count_if(pages.begin(), pages.end(),
                    [](auto p) { return p.VirtualAttributes.Valid != 0; }));
#elif defined(__linux__)
  std::vector<unsigned char> vec(length / page);
#else
  std::vector<char> vec(length / page); // the BSDs' mincore takes char
#endif
#if !defined(_WIN32)
  NTEST_CHECK_EQ(mincore(reinterpret_cast<void *>(begin), length, vec.data()),
                 0);
  return static_cast<size_t>(
      std::count_if(vec.begin(), vec.end(), [](auto c) { return c & 1; }));
#endif
}

// The kernel's flags for the mapping that holds an address: "hg" when it asks
// for huge pages, "nh" when it refuses them.
std::string page_flags(const void *address) {
  std::ifstream smaps("/proc/self/smaps");
  auto at = reinterpret_cast<uintptr_t>(address);
  bool inside = false;
  for (std::string line; std::getline(smaps, line);) {
    uintptr_t low = 0, high = 0;
    if (std::sscanf(line.c_str(), "%" SCNxPTR "-%" SCNxPTR " ", &low, &high) ==
        2) {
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
#if defined(_WIN32) // KiB of address space overflow a long
  PROCESS_MEMORY_COUNTERS counters;
  return !mapped && GetProcessMemoryInfo(GetCurrentProcess(), &counters,
                                         sizeof counters)
             ? static_cast<long>(counters.WorkingSetSize / 1024)
             : -1;
#elif defined(__APPLE__)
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

#if defined(_WIN32)
size_t commit_available() {
  MEMORYSTATUSEX status = {};
  status.dwLength = sizeof status;
  return GlobalMemoryStatusEx(&status) ? status.ullAvailPageFile : 0;
}

bool limit_commit(size_t extra) {
  HANDLE process = GetCurrentProcess();
  PROCESS_MEMORY_COUNTERS_EX usage = {};
  if (!GetProcessMemoryInfo(process,
                            reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&usage),
                            sizeof usage)) {
    return false;
  }
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job == nullptr) {
    return false;
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {};
  limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
  limit.ProcessMemoryLimit = usage.PrivateUsage + extra;
  bool limited = SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                         &limit, sizeof limit) &&
                 AssignProcessToJobObject(job, process);
  CloseHandle(job);
  return limited;
}

bool forks() { return false; }

int in_child(const std::function<int()> &, unsigned) { return -1; }

void on_clock(const std::function<void()> *) {}

bool single_step(const std::function<void()> &, const std::function<void()> &) {
  return false;
}

bool limit_address_space(size_t) { return false; }

bool lock_page(void *page, bool lock) {
  return (lock ? VirtualLock(page, page_size())
               : VirtualUnlock(page, page_size())) != 0;
}
#else
size_t commit_available() { return SIZE_MAX; }

bool forks() { return true; }

int in_child(const std::function<int()> &work, unsigned seconds) {
  pid_t child = fork();
  if (child == 0) {
    alarm(seconds);
    _exit(work());
  }
  int status = 0;
  return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status)
             ? WEXITSTATUS(status)
             : -1;
}

// A pointer: threads read the clock as they exit, after their destructors.
static thread_local const std::function<void()> *clock_hook = nullptr;

void on_clock(const std::function<void()> *hook) { clock_hook = hook; }

// Stands in for the system's, which it calls.
extern "C" int clock_gettime(clockid_t id, struct timespec *now) noexcept(
    noexcept(::clock_gettime(id, now))) {
  static const auto system = reinterpret_cast<int (*)(clockid_t, timespec *)>(
      dlsym(RTLD_NEXT, "clock_gettime"));
  if (const auto *hook = std::exchange(clock_hook, nullptr)) {
    (*hook)();
  }
  return system(id, now);
}

// Not under a sanitizer: a step may be inside its runtime, with its locks held,
// and the many more steps take long.
#if defined(__linux__) && defined(__x86_64__) &&                               \
    !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
static const std::function<void()> *step_hook = nullptr;

bool single_step(const std::function<void()> &work,
                 const std::function<void()> &hook) {
  struct sigaction action = {}, old = {};
  action.sa_handler = [](int) { (*step_hook)(); };
  step_hook = &hook;
  if (sigaction(SIGTRAP, &action, &old) != 0) {
    return false;
  }
  constexpr unsigned long long trap = 0x100; // the flags' TF
  __builtin_ia32_writeeflags_u64(__builtin_ia32_readeflags_u64() | trap);
  work();
  __builtin_ia32_writeeflags_u64(__builtin_ia32_readeflags_u64() & ~trap);
  return sigaction(SIGTRAP, &old, nullptr) == 0;
}
#else
bool single_step(const std::function<void()> &, const std::function<void()> &) {
  return false;
}
#endif

bool limit_address_space(size_t bytes) {
  if (!std::in_range<rlim_t>(bytes)) {
    return false;
  }
  auto budget = static_cast<rlim_t>(bytes);
  struct rlimit limit = {budget, budget};
  return setrlimit(RLIMIT_AS, &limit) == 0;
}

bool lock_page(void *page, bool lock) {
  return (lock ? mlock(page, page_size()) : munlock(page, page_size())) == 0;
}
#endif
