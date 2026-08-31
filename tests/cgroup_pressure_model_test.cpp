#include <cstdint>
#include <limits>
#include <string>

#include <gtest/gtest.h>

#include "experiments/vm/cgroup_pressure_model.h"

namespace {

constexpr char kEvents[] = "low 1\nhigh 2\nmax 3\noom 4\noom_kill 5\n"
                           "oom_group_kill 6\nfuture 7\n";
constexpr char kPressure[] =
    "some avg10=0.00 avg60=1.25 avg300=2.50 total=123\n"
    "full avg10=0.00 avg60=0.50 avg300=1.00 total=45\n";

bool parse_snapshot(const std::string &current, const std::string &high,
                    const std::string &maximum, const std::string &events,
                    const std::string &pressure,
                    nalloc_cgroup_memory_snapshot *snapshot) {
  return nalloc_cgroup_memory_snapshot_parse(
      current.data(), current.size(), high.data(), high.size(), maximum.data(),
      maximum.size(), events.data(), events.size(), pressure.data(),
      pressure.size(), snapshot);
}

TEST(CgroupPressureModel, FreezesCompactCallerOwnedRecords) {
  EXPECT_EQ(sizeof(nalloc_cgroup_memory_snapshot), 88U);
  EXPECT_EQ(sizeof(nalloc_cgroup_memory_delta), 88U);
  EXPECT_EQ(NALLOC_CGROUP_PRESSURE_INPUT_LIMIT, 4096U);
}

TEST(CgroupPressureModel, ParsesBoundedSnapshotAndIgnoresFutureEventKeys) {
  nalloc_cgroup_memory_snapshot snapshot{};
  ASSERT_TRUE(parse_snapshot("8192\n", "16384\n", "32768\n", kEvents, kPressure,
                             &snapshot));
  EXPECT_EQ(snapshot.current_bytes, 8192U);
  EXPECT_EQ(snapshot.high_bytes, 16384U);
  EXPECT_EQ(snapshot.max_bytes, 32768U);
  EXPECT_EQ(snapshot.high_unbounded, 0U);
  EXPECT_EQ(snapshot.max_unbounded, 0U);
  EXPECT_EQ(snapshot.high_events, 2U);
  EXPECT_EQ(snapshot.max_events, 3U);
  EXPECT_EQ(snapshot.oom_events, 4U);
  EXPECT_EQ(snapshot.oom_kill_events, 5U);
  EXPECT_EQ(snapshot.oom_group_kill_events, 6U);
  EXPECT_EQ(snapshot.some_stall_microseconds, 123U);
  EXPECT_EQ(snapshot.full_stall_microseconds, 45U);
}

TEST(CgroupPressureModel, AcceptsUnboundedLimitsAndOptionalGroupKillCounter) {
  constexpr char events[] = "low 0\nhigh 0\nmax 0\noom 0\noom_kill 0\n";
  nalloc_cgroup_memory_snapshot snapshot{};
  ASSERT_TRUE(
      parse_snapshot("1", "max\n", " max \n", events, kPressure, &snapshot));
  EXPECT_EQ(snapshot.high_unbounded, 1U);
  EXPECT_EQ(snapshot.max_unbounded, 1U);
  EXPECT_EQ(snapshot.high_bytes, 0U);
  EXPECT_EQ(snapshot.max_bytes, 0U);
  EXPECT_EQ(snapshot.oom_group_kill_events, 0U);
}

TEST(CgroupPressureModel, AcceptsUnsignedBoundaryCounters) {
  const std::string maximum =
      std::to_string(std::numeric_limits<std::uint64_t>::max());
  const std::string events = "high " + maximum + "\nmax 0\noom 0\noom_kill 0\n";
  const std::string pressure =
      "some avg10=0.00 total=" + maximum + "\nfull avg10=0.00 total=0\n";
  nalloc_cgroup_memory_snapshot snapshot{};
  ASSERT_TRUE(
      parse_snapshot(maximum, maximum, maximum, events, pressure, &snapshot));
  EXPECT_EQ(snapshot.current_bytes, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(snapshot.high_events, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(snapshot.some_stall_microseconds,
            std::numeric_limits<std::uint64_t>::max());
}

TEST(CgroupPressureModel, ComputesHeadroomCounterDeltasAndSeverity) {
  nalloc_cgroup_memory_snapshot before{};
  nalloc_cgroup_memory_snapshot after{};
  ASSERT_TRUE(
      parse_snapshot("8192", "16384", "32768", kEvents, kPressure, &before));
  after = before;
  after.current_bytes = 12288U;
  after.high_events += 4U;
  after.max_events += 2U;
  after.some_stall_microseconds += 11U;
  after.full_stall_microseconds += 3U;
  nalloc_cgroup_memory_delta delta{};
  ASSERT_TRUE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.current_bytes, 12288U);
  EXPECT_EQ(delta.effective_limit_bytes, 16384U);
  EXPECT_EQ(delta.headroom_bytes, 4096U);
  EXPECT_EQ(delta.has_effective_limit, 1U);
  EXPECT_EQ(delta.high_events, 4U);
  EXPECT_EQ(delta.max_events, 2U);
  EXPECT_EQ(delta.some_stall_microseconds, 11U);
  EXPECT_EQ(delta.full_stall_microseconds, 3U);
  EXPECT_EQ(delta.level, NALLOC_CGROUP_PRESSURE_MAX);

  after.oom_kill_events += 1U;
  ASSERT_TRUE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.level, NALLOC_CGROUP_PRESSURE_OOM);
}

TEST(CgroupPressureModel, UnboundedSnapshotDoesNotInventHeadroomOrPressure) {
  nalloc_cgroup_memory_snapshot before{};
  ASSERT_TRUE(
      parse_snapshot("8192", "max", "max", kEvents, kPressure, &before));
  nalloc_cgroup_memory_snapshot after = before;
  after.current_bytes = 16384U;
  after.some_stall_microseconds += 5U;
  nalloc_cgroup_memory_delta delta{};
  ASSERT_TRUE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.has_effective_limit, 0U);
  EXPECT_EQ(delta.effective_limit_bytes, 0U);
  EXPECT_EQ(delta.headroom_bytes, 0U);
  EXPECT_EQ(delta.level, NALLOC_CGROUP_PRESSURE_NONE);
  EXPECT_EQ(delta.some_stall_microseconds, 5U);
}

TEST(CgroupPressureModel,
     RejectsMalformedOrOversizedInputWithoutOutputMutation) {
  const nalloc_cgroup_memory_snapshot sentinel{1U, 2U, 3U,  4U, 5U, 6U,  7U,
                                               8U, 9U, 10U, 1U, 1U, {0U}};
  nalloc_cgroup_memory_snapshot snapshot = sentinel;
  EXPECT_FALSE(parse_snapshot("1x", "2", "3", kEvents, kPressure, &snapshot));
  EXPECT_EQ(snapshot.current_bytes, sentinel.current_bytes);
  EXPECT_EQ(snapshot.high_events, sentinel.high_events);

  std::string oversized(NALLOC_CGROUP_PRESSURE_INPUT_LIMIT + 1U, '1');
  EXPECT_FALSE(
      parse_snapshot(oversized, "2", "3", kEvents, kPressure, &snapshot));
  EXPECT_EQ(snapshot.current_bytes, sentinel.current_bytes);

  constexpr char duplicate[] = "high 1\nhigh 2\nmax 0\noom 0\noom_kill 0\n";
  EXPECT_FALSE(parse_snapshot("1", "2", "3", duplicate, kPressure, &snapshot));
  EXPECT_EQ(snapshot.current_bytes, sentinel.current_bytes);

  const std::string overflow =
      std::to_string(std::numeric_limits<std::uint64_t>::max()) + "0";
  EXPECT_FALSE(
      parse_snapshot(overflow, "2", "3", kEvents, kPressure, &snapshot));
  EXPECT_EQ(snapshot.current_bytes, sentinel.current_bytes);
}

TEST(CgroupPressureModel, RejectsCounterResetWithoutChangingDelta) {
  nalloc_cgroup_memory_snapshot before{};
  ASSERT_TRUE(parse_snapshot("1", "2", "3", kEvents, kPressure, &before));
  nalloc_cgroup_memory_snapshot after = before;
  --after.some_stall_microseconds;
  const nalloc_cgroup_memory_delta sentinel{
      1U,  2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 1U, NALLOC_CGROUP_PRESSURE_OOM,
      {0U}};
  nalloc_cgroup_memory_delta delta = sentinel;
  EXPECT_FALSE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.current_bytes, sentinel.current_bytes);
  EXPECT_EQ(delta.level, sentinel.level);

  after = before;
  after.high_unbounded = 1U;
  after.high_bytes = 1U;
  delta = sentinel;
  EXPECT_FALSE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.current_bytes, sentinel.current_bytes);

  after = before;
  after.reserved[3] = 1U;
  delta = sentinel;
  EXPECT_FALSE(nalloc_cgroup_memory_delta_compute(&before, &after, &delta));
  EXPECT_EQ(delta.current_bytes, sentinel.current_bytes);
}

} // namespace
