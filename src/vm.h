#ifndef NALLOC_VM_H
#define NALLOC_VM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Internal callers bound all sums/products below SIZE_MAX and use native-page
 * multiples with power-of-two alignment. Mapping does not prefault the body. */
static inline size_t na_round(size_t bytes, size_t alignment) {
  return (bytes + alignment - 1U) & ~(alignment - 1U);
}
void *na_vm_map(size_t bytes, size_t alignment, size_t page, bool huge);
void na_vm_unmap(void *body, size_t bytes, size_t page);
#endif
