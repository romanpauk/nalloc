#ifndef NALLOC_EXPERIMENTS_VM_CGROUP_PRESSURE_MODEL_H
#define NALLOC_EXPERIMENTS_VM_CGROUP_PRESSURE_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NALLOC_CGROUP_PRESSURE_INPUT_LIMIT ((size_t)4096U)

typedef uint8_t nalloc_cgroup_pressure_level;

#define NALLOC_CGROUP_PRESSURE_NONE ((nalloc_cgroup_pressure_level)0U)
#define NALLOC_CGROUP_PRESSURE_HIGH ((nalloc_cgroup_pressure_level)1U)
#define NALLOC_CGROUP_PRESSURE_MAX ((nalloc_cgroup_pressure_level)2U)
#define NALLOC_CGROUP_PRESSURE_OOM ((nalloc_cgroup_pressure_level)3U)

typedef struct {
  uint64_t current_bytes;
  uint64_t high_bytes;
  uint64_t max_bytes;
  uint64_t high_events;
  uint64_t max_events;
  uint64_t oom_events;
  uint64_t oom_kill_events;
  uint64_t oom_group_kill_events;
  uint64_t some_stall_microseconds;
  uint64_t full_stall_microseconds;
  uint8_t high_unbounded;
  uint8_t max_unbounded;
  uint8_t reserved[6];
} nalloc_cgroup_memory_snapshot;

typedef struct {
  uint64_t current_bytes;
  uint64_t effective_limit_bytes;
  uint64_t headroom_bytes;
  uint64_t high_events;
  uint64_t max_events;
  uint64_t oom_events;
  uint64_t oom_kill_events;
  uint64_t oom_group_kill_events;
  uint64_t some_stall_microseconds;
  uint64_t full_stall_microseconds;
  uint8_t has_effective_limit;
  uint8_t level;
  uint8_t reserved[6];
} nalloc_cgroup_memory_delta;

bool nalloc_cgroup_memory_snapshot_parse(
    const char *current, size_t current_size, const char *high,
    size_t high_size, const char *maximum, size_t maximum_size,
    const char *events, size_t events_size, const char *pressure,
    size_t pressure_size, nalloc_cgroup_memory_snapshot *snapshot);

bool nalloc_cgroup_memory_delta_compute(
    const nalloc_cgroup_memory_snapshot *before,
    const nalloc_cgroup_memory_snapshot *after,
    nalloc_cgroup_memory_delta *delta);

#ifdef __cplusplus
} // extern "C"
#endif

#endif
