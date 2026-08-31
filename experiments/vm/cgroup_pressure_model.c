#include "experiments/vm/cgroup_pressure_model.h"

#include <limits.h>
#include <string.h>

_Static_assert(sizeof(nalloc_cgroup_memory_snapshot) == 88U,
               "cgroup memory snapshot layout changed");
_Static_assert(sizeof(nalloc_cgroup_memory_delta) == 88U,
               "cgroup memory delta layout changed");

typedef struct {
  const char *cursor;
  const char *end;
} nalloc_cgroup_text;

static bool nalloc_cgroup_is_space(char value) {
  return value == ' ' || value == '\t' || value == '\n' || value == '\r';
}

static void nalloc_cgroup_skip_space(nalloc_cgroup_text *text) {
  while (text->cursor != text->end && nalloc_cgroup_is_space(*text->cursor)) {
    ++text->cursor;
  }
}

static bool nalloc_cgroup_parse_u64(nalloc_cgroup_text *text, uint64_t *value) {
  uint64_t parsed = 0U;
  bool found = false;
  while (text->cursor != text->end && *text->cursor >= '0' &&
         *text->cursor <= '9') {
    const uint64_t digit = (uint64_t)(unsigned int)(*text->cursor - '0');
    if (parsed > (UINT64_MAX - digit) / UINT64_C(10)) {
      return false;
    }
    parsed = parsed * UINT64_C(10) + digit;
    found = true;
    ++text->cursor;
  }
  if (!found) {
    return false;
  }
  *value = parsed;
  return true;
}

static bool nalloc_cgroup_scalar_parse(const char *input, size_t size,
                                       bool allow_max, uint64_t *value,
                                       uint8_t *unbounded) {
  if (input == NULL || size == 0U ||
      size > NALLOC_CGROUP_PRESSURE_INPUT_LIMIT || value == NULL ||
      unbounded == NULL) {
    return false;
  }
  nalloc_cgroup_text text = {input, input + size};
  nalloc_cgroup_skip_space(&text);
  if (allow_max && (size_t)(text.end - text.cursor) >= 3U &&
      memcmp(text.cursor, "max", 3U) == 0) {
    text.cursor += 3;
    nalloc_cgroup_skip_space(&text);
    if (text.cursor != text.end) {
      return false;
    }
    *value = 0U;
    *unbounded = UINT8_C(1);
    return true;
  }
  uint64_t parsed = 0U;
  if (!nalloc_cgroup_parse_u64(&text, &parsed)) {
    return false;
  }
  nalloc_cgroup_skip_space(&text);
  if (text.cursor != text.end) {
    return false;
  }
  *value = parsed;
  *unbounded = 0U;
  return true;
}

static bool nalloc_cgroup_name_equal(const char *name, size_t length,
                                     const char *expected) {
  return strlen(expected) == length && memcmp(name, expected, length) == 0;
}

static bool nalloc_cgroup_events_parse(const char *input, size_t size,
                                       nalloc_cgroup_memory_snapshot *parsed) {
  if (input == NULL || size == 0U ||
      size > NALLOC_CGROUP_PRESSURE_INPUT_LIMIT || parsed == NULL) {
    return false;
  }
  enum {
    NALLOC_CGROUP_EVENT_HIGH = 1U << 0U,
    NALLOC_CGROUP_EVENT_MAX = 1U << 1U,
    NALLOC_CGROUP_EVENT_OOM = 1U << 2U,
    NALLOC_CGROUP_EVENT_OOM_KILL = 1U << 3U,
    NALLOC_CGROUP_EVENT_OOM_GROUP_KILL = 1U << 4U,
  };
  uint8_t found = 0U;
  nalloc_cgroup_text text = {input, input + size};
  while (true) {
    nalloc_cgroup_skip_space(&text);
    if (text.cursor == text.end) {
      break;
    }
    const char *const name = text.cursor;
    while (text.cursor != text.end && !nalloc_cgroup_is_space(*text.cursor)) {
      ++text.cursor;
    }
    const size_t name_length = (size_t)(text.cursor - name);
    nalloc_cgroup_skip_space(&text);
    uint64_t value = 0U;
    if (name_length == 0U || !nalloc_cgroup_parse_u64(&text, &value)) {
      return false;
    }
    uint8_t bit = 0U;
    uint64_t *destination = NULL;
    if (nalloc_cgroup_name_equal(name, name_length, "high")) {
      bit = NALLOC_CGROUP_EVENT_HIGH;
      destination = &parsed->high_events;
    } else if (nalloc_cgroup_name_equal(name, name_length, "max")) {
      bit = NALLOC_CGROUP_EVENT_MAX;
      destination = &parsed->max_events;
    } else if (nalloc_cgroup_name_equal(name, name_length, "oom")) {
      bit = NALLOC_CGROUP_EVENT_OOM;
      destination = &parsed->oom_events;
    } else if (nalloc_cgroup_name_equal(name, name_length, "oom_kill")) {
      bit = NALLOC_CGROUP_EVENT_OOM_KILL;
      destination = &parsed->oom_kill_events;
    } else if (nalloc_cgroup_name_equal(name, name_length, "oom_group_kill")) {
      bit = NALLOC_CGROUP_EVENT_OOM_GROUP_KILL;
      destination = &parsed->oom_group_kill_events;
    }
    if (bit != 0U) {
      if ((found & bit) != 0U) {
        return false;
      }
      found = (uint8_t)(found | bit);
      *destination = value;
    }
  }
  const uint8_t required = NALLOC_CGROUP_EVENT_HIGH | NALLOC_CGROUP_EVENT_MAX |
                           NALLOC_CGROUP_EVENT_OOM |
                           NALLOC_CGROUP_EVENT_OOM_KILL;
  return (found & required) == required;
}

static bool
nalloc_cgroup_pressure_parse(const char *input, size_t size,
                             nalloc_cgroup_memory_snapshot *parsed) {
  if (input == NULL || size == 0U ||
      size > NALLOC_CGROUP_PRESSURE_INPUT_LIMIT || parsed == NULL) {
    return false;
  }
  uint8_t found = 0U;
  nalloc_cgroup_text text = {input, input + size};
  while (true) {
    nalloc_cgroup_skip_space(&text);
    if (text.cursor == text.end) {
      break;
    }
    const char *const category = text.cursor;
    while (text.cursor != text.end && !nalloc_cgroup_is_space(*text.cursor)) {
      ++text.cursor;
    }
    const size_t category_length = (size_t)(text.cursor - category);
    uint64_t total = 0U;
    bool total_found = false;
    while (text.cursor != text.end && *text.cursor != '\n' &&
           *text.cursor != '\r') {
      while (text.cursor != text.end &&
             (*text.cursor == ' ' || *text.cursor == '\t')) {
        ++text.cursor;
      }
      if (text.cursor == text.end || *text.cursor == '\n' ||
          *text.cursor == '\r') {
        break;
      }
      const char *const key = text.cursor;
      while (text.cursor != text.end && *text.cursor != '=' &&
             !nalloc_cgroup_is_space(*text.cursor)) {
        ++text.cursor;
      }
      const size_t key_length = (size_t)(text.cursor - key);
      if (text.cursor == text.end || *text.cursor != '=') {
        return false;
      }
      ++text.cursor;
      if (nalloc_cgroup_name_equal(key, key_length, "total")) {
        if (total_found || !nalloc_cgroup_parse_u64(&text, &total)) {
          return false;
        }
        total_found = true;
      } else {
        const char *const value = text.cursor;
        while (text.cursor != text.end &&
               !nalloc_cgroup_is_space(*text.cursor)) {
          ++text.cursor;
        }
        if (value == text.cursor) {
          return false;
        }
      }
    }
    if (!total_found) {
      return false;
    }
    uint8_t bit = 0U;
    uint64_t *destination = NULL;
    if (nalloc_cgroup_name_equal(category, category_length, "some")) {
      bit = UINT8_C(1);
      destination = &parsed->some_stall_microseconds;
    } else if (nalloc_cgroup_name_equal(category, category_length, "full")) {
      bit = UINT8_C(2);
      destination = &parsed->full_stall_microseconds;
    }
    if (bit != 0U) {
      if ((found & bit) != 0U) {
        return false;
      }
      found = (uint8_t)(found | bit);
      *destination = total;
    }
  }
  return found == UINT8_C(3);
}

static bool nalloc_cgroup_snapshot_is_canonical(
    const nalloc_cgroup_memory_snapshot *snapshot) {
  if (snapshot == NULL || snapshot->high_unbounded > 1U ||
      snapshot->max_unbounded > 1U ||
      (snapshot->high_unbounded != 0U && snapshot->high_bytes != 0U) ||
      (snapshot->max_unbounded != 0U && snapshot->max_bytes != 0U)) {
    return false;
  }
  for (size_t index = 0U; index < sizeof(snapshot->reserved); ++index) {
    if (snapshot->reserved[index] != 0U) {
      return false;
    }
  }
  return true;
}

bool nalloc_cgroup_memory_snapshot_parse(
    const char *current, size_t current_size, const char *high,
    size_t high_size, const char *maximum, size_t maximum_size,
    const char *events, size_t events_size, const char *pressure,
    size_t pressure_size, nalloc_cgroup_memory_snapshot *snapshot) {
  if (snapshot == NULL) {
    return false;
  }
  nalloc_cgroup_memory_snapshot parsed = {0};
  uint8_t current_unbounded = 0U;
  if (!nalloc_cgroup_scalar_parse(current, current_size, false,
                                  &parsed.current_bytes, &current_unbounded) ||
      !nalloc_cgroup_scalar_parse(high, high_size, true, &parsed.high_bytes,
                                  &parsed.high_unbounded) ||
      !nalloc_cgroup_scalar_parse(maximum, maximum_size, true,
                                  &parsed.max_bytes, &parsed.max_unbounded) ||
      !nalloc_cgroup_events_parse(events, events_size, &parsed) ||
      !nalloc_cgroup_pressure_parse(pressure, pressure_size, &parsed)) {
    return false;
  }
  *snapshot = parsed;
  return true;
}

bool nalloc_cgroup_memory_delta_compute(
    const nalloc_cgroup_memory_snapshot *before,
    const nalloc_cgroup_memory_snapshot *after,
    nalloc_cgroup_memory_delta *delta) {
  if (before == NULL || after == NULL || delta == NULL ||
      !nalloc_cgroup_snapshot_is_canonical(before) ||
      !nalloc_cgroup_snapshot_is_canonical(after) ||
      after->high_events < before->high_events ||
      after->max_events < before->max_events ||
      after->oom_events < before->oom_events ||
      after->oom_kill_events < before->oom_kill_events ||
      after->oom_group_kill_events < before->oom_group_kill_events ||
      after->some_stall_microseconds < before->some_stall_microseconds ||
      after->full_stall_microseconds < before->full_stall_microseconds) {
    return false;
  }
  nalloc_cgroup_memory_delta computed = {
      .current_bytes = after->current_bytes,
      .high_events = after->high_events - before->high_events,
      .max_events = after->max_events - before->max_events,
      .oom_events = after->oom_events - before->oom_events,
      .oom_kill_events = after->oom_kill_events - before->oom_kill_events,
      .oom_group_kill_events =
          after->oom_group_kill_events - before->oom_group_kill_events,
      .some_stall_microseconds =
          after->some_stall_microseconds - before->some_stall_microseconds,
      .full_stall_microseconds =
          after->full_stall_microseconds - before->full_stall_microseconds,
  };
  if (after->high_unbounded == 0U || after->max_unbounded == 0U) {
    computed.has_effective_limit = UINT8_C(1);
    if (after->high_unbounded != 0U) {
      computed.effective_limit_bytes = after->max_bytes;
    } else if (after->max_unbounded != 0U) {
      computed.effective_limit_bytes = after->high_bytes;
    } else {
      computed.effective_limit_bytes = after->high_bytes < after->max_bytes
                                           ? after->high_bytes
                                           : after->max_bytes;
    }
    computed.headroom_bytes =
        computed.current_bytes < computed.effective_limit_bytes
            ? computed.effective_limit_bytes - computed.current_bytes
            : 0U;
  }
  if (computed.oom_events != 0U || computed.oom_kill_events != 0U ||
      computed.oom_group_kill_events != 0U) {
    computed.level = NALLOC_CGROUP_PRESSURE_OOM;
  } else if (computed.max_events != 0U) {
    computed.level = NALLOC_CGROUP_PRESSURE_MAX;
  } else if (computed.high_events != 0U) {
    computed.level = NALLOC_CGROUP_PRESSURE_HIGH;
  } else {
    computed.level = NALLOC_CGROUP_PRESSURE_NONE;
  }
  *delta = computed;
  return true;
}
