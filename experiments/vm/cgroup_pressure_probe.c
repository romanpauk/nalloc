#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "experiments/vm/cgroup_pressure_model.h"

#define NALLOC_CGROUP_PATH_CAPACITY ((size_t)4096U)

typedef struct {
  char bytes[NALLOC_CGROUP_PRESSURE_INPUT_LIMIT + 1U];
  size_t size;
} nalloc_cgroup_file;

typedef struct {
  int exit_code;
  int signal_number;
} nalloc_cgroup_child;

static bool nalloc_cgroup_file_read(const char *path,
                                    nalloc_cgroup_file *file) {
  const int descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return false;
  }
  size_t size = 0U;
  bool complete = false;
  while (size < sizeof(file->bytes)) {
    const ssize_t count =
        read(descriptor, file->bytes + size, sizeof(file->bytes) - size);
    if (count == 0) {
      complete = true;
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    size += (size_t)count;
  }
  const int close_status = close(descriptor);
  if (complete && size <= NALLOC_CGROUP_PRESSURE_INPUT_LIMIT &&
      close_status == 0) {
    file->size = size;
    return true;
  }
  return false;
}

static bool nalloc_cgroup_relative_path_is_safe(const char *path, size_t size) {
  if (size == 0U || path[0] != '/') {
    return false;
  }
  size_t component = 1U;
  for (size_t index = 1U; index <= size; ++index) {
    if (index != size && path[index] != '/') {
      continue;
    }
    if (index - component == 2U && path[component] == '.' &&
        path[component + 1U] == '.') {
      return false;
    }
    component = index + 1U;
  }
  return true;
}

static bool nalloc_cgroup_self_path(char *path, size_t capacity) {
  nalloc_cgroup_file membership = {{0}, 0U};
  if (!nalloc_cgroup_file_read("/proc/self/cgroup", &membership) ||
      membership.size < 4U || memcmp(membership.bytes, "0::/", 4U) != 0) {
    return false;
  }
  size_t relative_size = membership.size - 3U;
  while (relative_size != 0U &&
         (membership.bytes[relative_size + 2U] == '\n' ||
          membership.bytes[relative_size + 2U] == '\r')) {
    --relative_size;
  }
  static const char root[] = "/sys/fs/cgroup";
  if (!nalloc_cgroup_relative_path_is_safe(membership.bytes + 3U,
                                           relative_size) ||
      sizeof(root) - 1U + relative_size + 1U > capacity) {
    return false;
  }
  memcpy(path, root, sizeof(root) - 1U);
  memcpy(path + sizeof(root) - 1U, membership.bytes + 3U, relative_size);
  path[sizeof(root) - 1U + relative_size] = '\0';
  return true;
}

static bool nalloc_cgroup_path(char *path, size_t capacity,
                               const char *directory, const char *name) {
  const int count = snprintf(path, capacity, "%s/%s", directory, name);
  return count > 0 && (size_t)count < capacity;
}

static bool
nalloc_cgroup_snapshot_read(const char *directory,
                            nalloc_cgroup_memory_snapshot *snapshot) {
  static const char *const names[] = {
      "memory.current",      "memory.high",     "memory.max",
      "memory.events.local", "memory.pressure",
  };
  nalloc_cgroup_file files[5] = {{{0}, 0U}};
  char path[NALLOC_CGROUP_PATH_CAPACITY] = {0};
  for (size_t index = 0U; index < sizeof(names) / sizeof(names[0]); ++index) {
    if (!nalloc_cgroup_path(path, sizeof(path), directory, names[index]) ||
        !nalloc_cgroup_file_read(path, &files[index])) {
      if (index != 3U ||
          !nalloc_cgroup_path(path, sizeof(path), directory, "memory.events") ||
          !nalloc_cgroup_file_read(path, &files[index])) {
        return false;
      }
    }
  }
  return nalloc_cgroup_memory_snapshot_parse(
      files[0].bytes, files[0].size, files[1].bytes, files[1].size,
      files[2].bytes, files[2].size, files[3].bytes, files[3].size,
      files[4].bytes, files[4].size, snapshot);
}

static bool nalloc_cgroup_command_run(char *const *arguments,
                                      nalloc_cgroup_child *outcome) {
  const pid_t child = fork();
  if (child < 0) {
    return false;
  }
  if (child == 0) {
    execvp(arguments[0], arguments);
    _exit(127);
  }
  int status = 0;
  pid_t waited = 0;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != child) {
    return false;
  }
  outcome->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  outcome->signal_number = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
  return true;
}

int main(int argc, char **argv) {
  char self_path[NALLOC_CGROUP_PATH_CAPACITY] = {0};
  const char *directory = self_path;
  int command_index = 0;
  for (int index = 1; index < argc; ++index) {
    if (strcmp(argv[index], "--cgroup") == 0 && index + 1 < argc &&
        directory == self_path) {
      directory = argv[++index];
    } else if (strcmp(argv[index], "--") == 0 && index + 1 < argc) {
      command_index = index + 1;
      break;
    } else {
      fprintf(stderr,
              "usage: %s [--cgroup cgroup-v2-directory] [-- command ...]\n",
              argv[0]);
      return 2;
    }
  }
  if ((directory == self_path &&
       !nalloc_cgroup_self_path(self_path, sizeof(self_path))) ||
      directory[0] != '/') {
    fprintf(stderr, "cgroup-v2 path resolution failed\n");
    return 1;
  }
  nalloc_cgroup_memory_snapshot before = {0};
  nalloc_cgroup_memory_snapshot after = {0};
  nalloc_cgroup_memory_delta delta = {0};
  nalloc_cgroup_child child = {0, 0};
  if (!nalloc_cgroup_snapshot_read(directory, &before) ||
      (command_index != 0 &&
       !nalloc_cgroup_command_run(&argv[command_index], &child)) ||
      !nalloc_cgroup_snapshot_read(directory, &after) ||
      !nalloc_cgroup_memory_delta_compute(&before, &after, &delta)) {
    fprintf(stderr, "cgroup-v2 memory snapshot failed for %s\n", directory);
    return 1;
  }
  printf("cgroup,path=%s,current=%" PRIu64 ",high=%s,max=%s\n", directory,
         after.current_bytes, after.high_unbounded != 0U ? "max" : "bounded",
         after.max_unbounded != 0U ? "max" : "bounded");
  printf("limits,high_bytes=%" PRIu64 ",max_bytes=%" PRIu64
         ",effective=%" PRIu64 ",headroom=%" PRIu64 "\n",
         after.high_bytes, after.max_bytes, delta.effective_limit_bytes,
         delta.headroom_bytes);
  printf("events,high=%" PRIu64 ",max=%" PRIu64 ",oom=%" PRIu64
         ",oom_kill=%" PRIu64 ",oom_group_kill=%" PRIu64 "\n",
         after.high_events, after.max_events, after.oom_events,
         after.oom_kill_events, after.oom_group_kill_events);
  printf("delta,level=%u,high=%" PRIu64 ",max=%" PRIu64 ",oom=%" PRIu64
         ",some_us=%" PRIu64 ",full_us=%" PRIu64 "\n",
         (unsigned int)delta.level, delta.high_events, delta.max_events,
         delta.oom_events, delta.some_stall_microseconds,
         delta.full_stall_microseconds);
  printf("child,invoked=%u,exit=%d,signal=%d\n", command_index != 0 ? 1U : 0U,
         child.exit_code, child.signal_number);
  printf("result,bounded=%u\n", (unsigned int)delta.has_effective_limit);
  return 0;
}
