#ifndef NALLOC_TEST_CASES_H
#define NALLOC_TEST_CASES_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  const char *name;
  void (*run)(void);
} na_test_case;
extern const na_test_case na_tests[];
extern const size_t na_test_count;
#ifdef __cplusplus
}
#endif
#endif
