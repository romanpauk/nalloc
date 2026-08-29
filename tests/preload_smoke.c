#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(__GNUC__) && !defined(__clang__)
extern int nalloc_pointer_is_owned(const void *pointer)
    __attribute__((weak, access(none, 1)));
extern void *nalloc_malloc(size_t size) __attribute__((weak));
extern void *nalloc_calloc(size_t count, size_t size) __attribute__((weak));
extern void *nalloc_realloc(void *pointer, size_t size) __attribute__((weak));
extern void nalloc_free(void *pointer) __attribute__((weak));
extern void *nalloc_aligned_alloc(size_t alignment, size_t size)
    __attribute__((weak));
extern int nalloc_posix_memalign(void **output, size_t alignment, size_t size)
    __attribute__((weak));
#elif defined(__clang__)
extern int nalloc_pointer_is_owned(const void *pointer) __attribute__((weak));
extern void *nalloc_malloc(size_t size) __attribute__((weak));
extern void *nalloc_calloc(size_t count, size_t size) __attribute__((weak));
extern void *nalloc_realloc(void *pointer, size_t size) __attribute__((weak));
extern void nalloc_free(void *pointer) __attribute__((weak));
extern void *nalloc_aligned_alloc(size_t alignment, size_t size)
    __attribute__((weak));
extern int nalloc_posix_memalign(void **output, size_t alignment, size_t size)
    __attribute__((weak));
#else
#error "The initial preload smoke test requires ELF weak symbols"
#endif

static int pointer_is_aligned(const void *pointer, size_t alignment) {
  return ((uintptr_t)pointer & ((uintptr_t)alignment - (uintptr_t)1U)) == 0U;
}

#define REMOTE_POINTER_COUNT ((size_t)256U)

typedef struct {
  void *pointers[REMOTE_POINTER_COUNT];
} remote_free_batch;

static void *free_remote_batch(void *opaque) {
  remote_free_batch *batch = opaque;
  for (size_t index = 0U; index < REMOTE_POINTER_COUNT; ++index) {
    free(batch->pointers[index]);
  }
  return NULL;
}

int main(void) {
  if (nalloc_pointer_is_owned == NULL || nalloc_malloc == NULL ||
      nalloc_calloc == NULL || nalloc_realloc == NULL || nalloc_free == NULL ||
      nalloc_aligned_alloc == NULL || nalloc_posix_memalign == NULL) {
    return 1;
  }

  for (unsigned int attempt = 0U; attempt < 2U; ++attempt) {
    void *empty = malloc(0U);
    if (empty == NULL || nalloc_pointer_is_owned(empty) == 0) {
      return 2;
    }
    free(empty);
  }

  unsigned char *bytes = malloc(37U);
  if (bytes == NULL || nalloc_pointer_is_owned(bytes) == 0 ||
      !pointer_is_aligned(bytes, _Alignof(max_align_t))) {
    return 2;
  }
  for (size_t index = 0U; index < 37U; ++index) {
    bytes[index] = (unsigned char)(index + 1U);
  }
  unsigned char *resized = realloc(bytes, 8192U);
  if (resized == NULL) {
    free(bytes);
    return 3;
  }
  bytes = resized;
  if (nalloc_pointer_is_owned(bytes) == 0) {
    return 3;
  }
  for (size_t index = 0U; index < 37U; ++index) {
    if (bytes[index] != (unsigned char)(index + 1U)) {
      return 4;
    }
  }
  free(bytes);

  unsigned char *zero = calloc(257U, 3U);
  if (zero == NULL || nalloc_pointer_is_owned(zero) == 0) {
    return 5;
  }
  for (size_t index = 0U; index < (size_t)257U * 3U; ++index) {
    if (zero[index] != 0U) {
      return 6;
    }
  }
  free(zero);

  void *aligned = aligned_alloc(4096U, 8192U);
  if (aligned == NULL || !pointer_is_aligned(aligned, 4096U) ||
      nalloc_pointer_is_owned(aligned) == 0) {
    return 7;
  }
  free(aligned);

  void *posix = NULL;
  if (posix_memalign(&posix, 256U, 777U) != 0 || posix == NULL ||
      !pointer_is_aligned(posix, 256U) || nalloc_pointer_is_owned(posix) == 0) {
    return 8;
  }
  free(posix);

  volatile size_t oversized_count = SIZE_MAX;
  errno = 0;
  if (calloc(oversized_count, 2U) != NULL || errno != ENOMEM) {
    return 9;
  }
  errno = 0;
  if (malloc(oversized_count) != NULL || errno != ENOMEM) {
    return 10;
  }
  void *zero_realloc = realloc(NULL, 0U);
  if (zero_realloc == NULL) {
    return 11;
  }
  free(zero_realloc);

  remote_free_batch batch = {{NULL}};
  void *original[REMOTE_POINTER_COUNT] = {NULL};
  for (size_t index = 0U; index < REMOTE_POINTER_COUNT; ++index) {
    batch.pointers[index] = malloc(64U);
    if (batch.pointers[index] == NULL ||
        nalloc_pointer_is_owned(batch.pointers[index]) == 0) {
      return 12;
    }
    original[index] = batch.pointers[index];
  }
  pthread_t consumer;
  if (pthread_create(&consumer, NULL, free_remote_batch, &batch) != 0 ||
      pthread_join(consumer, NULL) != 0) {
    return 13;
  }
  unsigned char reused[REMOTE_POINTER_COUNT] = {0U};
  for (size_t index = 0U; index < REMOTE_POINTER_COUNT; ++index) {
    batch.pointers[index] = malloc(64U);
    if (batch.pointers[index] == NULL) {
      return 14;
    }
    size_t original_index = 0U;
    while (original_index < REMOTE_POINTER_COUNT &&
           original[original_index] != batch.pointers[index]) {
      ++original_index;
    }
    if (original_index == REMOTE_POINTER_COUNT ||
        reused[original_index] != 0U) {
      return 15;
    }
    reused[original_index] = 1U;
  }
  for (size_t index = 0U; index < REMOTE_POINTER_COUNT; ++index) {
    free(batch.pointers[index]);
  }
  free(NULL);
  return 0;
}
