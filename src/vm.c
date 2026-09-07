#define _GNU_SOURCE
#include "vm.h"

#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

size_t na_vm_page(void) {
  long page = sysconf(_SC_PAGESIZE);
  if (page < 4096 || page > 65536 || (page & (page - 1)) != 0) {
    errno = ENOTSUP;
    return 0;
  }
  return (size_t)page;
}

/* Both maps have native-page guards. Trimming alignment padding keeps the
 * retained reservation to body + two guards, without touching any body page. */
void *na_vm_map(size_t bytes, size_t alignment, size_t page, bool huge) {
  size_t total = bytes + alignment + 2U * page;
  unsigned char *base =
      mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    return NULL;
  }
  unsigned char *body =
      (unsigned char *)na_round((uintptr_t)base + page, alignment);
  if (mprotect(body, bytes, PROT_READ | PROT_WRITE) != 0 ||
      (!huge && madvise(body, bytes, MADV_NOHUGEPAGE) != 0)) {
    int error = errno;
    (void)munmap(base, total);
    errno = error;
    return NULL;
  }
  size_t prefix = (size_t)(body - page - base);
  size_t suffix = total - prefix - bytes - 2U * page;
  if (prefix != 0 && munmap(base, prefix) != 0) {
    int error = errno;
    (void)munmap(base, total);
    errno = error;
    return NULL;
  }
  if (suffix != 0 && munmap(body + bytes + page, suffix) != 0) {
    int error = errno;
    (void)munmap(base + prefix, total - prefix);
    errno = error;
    return NULL;
  }
  if (huge) {
    (void)madvise(body, bytes, MADV_HUGEPAGE); /* Advice may fall back. */
  }
  return body;
}

void na_vm_unmap(void *body, size_t bytes, size_t page) {
  (void)munmap((unsigned char *)body - page, bytes + 2U * page);
}
