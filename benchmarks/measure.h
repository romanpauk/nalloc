#ifndef NALLOC_BENCH_MEASURE_H
#define NALLOC_BENCH_MEASURE_H
#include <benchmark/benchmark.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

// User-mode hardware counters of the calling thread. An event the host does
// not offer reads as -1 and is left out of the report. Six events fit the
// core's counters without multiplexing; cache misses are L2 misses on Zen.
class Counters {
public:
  static constexpr size_t N = 6;
  static constexpr const char *names[N] = {"instructions",  "cycles",
                                           "branch_misses", "l1d_misses",
                                           "l2_misses",     "dtlb_misses"};

  Counters() {
    constexpr uint64_t read_miss = PERF_COUNT_HW_CACHE_OP_READ << 8 |
                                   PERF_COUNT_HW_CACHE_RESULT_MISS << 16;
    const std::array<std::pair<uint32_t, uint64_t>, N> events = {{
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES},
        {PERF_TYPE_HW_CACHE, PERF_COUNT_HW_CACHE_L1D | read_miss},
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES},
        {PERF_TYPE_HW_CACHE, PERF_COUNT_HW_CACHE_DTLB | read_miss},
    }};
    for (size_t i = 0; i < N; ++i) {
      perf_event_attr attr{};
      attr.size = sizeof attr;
      attr.type = events[i].first;
      attr.config = events[i].second;
      attr.disabled = 1;
      attr.exclude_kernel = 1;
      attr.exclude_hv = 1;
      attr.read_format =
          PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
      fd[i] =
          static_cast<int>(syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0));
    }
  }
  ~Counters() {
    for (int f : fd) {
      if (f >= 0) {
        close(f);
      }
    }
  }
  Counters(const Counters &) = delete;
  Counters &operator=(const Counters &) = delete;

  void start() {
    for (int f : fd) {
      if (f >= 0) {
        ioctl(f, PERF_EVENT_IOC_RESET, 0);
        ioctl(f, PERF_EVENT_IOC_ENABLE, 0);
      }
    }
  }
  // Counts since start, scaled when the kernel multiplexed an event.
  std::array<double, N> stop() {
    std::array<double, N> counts{};
    for (size_t i = 0; i < N; ++i) {
      uint64_t value[3] = {};
      counts[i] = -1;
      if (fd[i] >= 0) {
        ioctl(fd[i], PERF_EVENT_IOC_DISABLE, 0);
        if (read(fd[i], value, sizeof value) == sizeof value && value[2] != 0) {
          counts[i] = static_cast<double>(value[0]) *
                      static_cast<double>(value[1]) /
                      static_cast<double>(value[2]);
        }
      }
    }
    return counts;
  }

private:
  std::array<int, N> fd{};
};

inline double resident_mb() {
  long pages = 0, resident = 0;
  if (FILE *file = std::fopen("/proc/self/statm", "r")) {
    if (std::fscanf(file, "%ld %ld", &pages, &resident) != 2) {
      resident = 0;
    }
    std::fclose(file);
  }
  return static_cast<double>(resident) *
         static_cast<double>(sysconf(_SC_PAGESIZE)) / (1 << 20);
}

// The process's peak resident memory. Unlike ru_maxrss it starts afresh at
// exec, so it does not include the process that launched the benchmark.
inline double peak_resident_mb() {
  long kb = 0;
  if (FILE *file = std::fopen("/proc/self/status", "r")) {
    char line[256];
    while (std::fgets(line, sizeof line, file) != nullptr &&
           std::sscanf(line, "VmHWM: %ld kB", &kb) != 1) {
    }
    std::fclose(file);
  }
  return static_cast<double>(kb) / 1024;
}

inline long minor_faults(int who) {
  struct rusage usage{};
  (void)getrusage(who, &usage);
  return usage.ru_minflt;
}

// Adds per-operation counters to a benchmark: hardware counts and minor faults
// of each thread, summed over threads and divided by the operations of all of
// them, and, from the first thread, resident memory at the end and the
// process's peak. Declare it before the objects the benchmark frees, so that
// resident memory is read after they are gone.
class Measure {
public:
  explicit Measure(benchmark::State &state, double operations = 1)
      : state(state), operations(operations),
        faults(minor_faults(RUSAGE_THREAD)) {
    counters.start();
  }
  ~Measure() { report(); }
  Measure(const Measure &) = delete;
  Measure &operator=(const Measure &) = delete;

  // Adds counts gathered by other threads, already summed.
  void add(const std::array<double, Counters::N> &counts, double more_faults) {
    for (size_t i = 0; i < Counters::N; ++i) {
      extra[i] = counts[i] < 0 || extra[i] < 0 ? -1 : extra[i] + counts[i];
    }
    extra_faults += more_faults;
  }

private:
  void report() {
    auto counts = counters.stop();
    const auto per = benchmark::Counter::kAvgIterations;
    for (size_t i = 0; i < Counters::N; ++i) {
      if (counts[i] >= 0 && extra[i] >= 0) {
        state.counters[Counters::names[i]] =
            benchmark::Counter((counts[i] + extra[i]) / operations, per);
      }
    }
    state.counters["minor_faults"] = benchmark::Counter(
        (static_cast<double>(minor_faults(RUSAGE_THREAD) - faults) +
         extra_faults) /
            operations,
        per);
    if (state.thread_index() == 0) {
      state.counters["rss_mb"] = resident_mb();
      state.counters["peak_rss_mb"] = peak_resident_mb();
    }
  }

  benchmark::State &state;
  double operations;
  long faults;
  Counters counters;
  std::array<double, Counters::N> extra{};
  double extra_faults = 0;
};
#endif
