#include <stddef.h>
#include <stdio.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
#endif

static void report_compiler(void) {
#if defined(__clang__)
  printf("compiler=clang %s\n", __clang_version__);
#elif defined(__GNUC__)
  printf("compiler=gcc %s\n", __VERSION__);
#elif defined(_MSC_VER)
  printf("compiler=msvc %d\n", _MSC_VER);
#else
  printf("compiler=unknown\n");
#endif
}

static void report_platform(void) {
#if defined(_WIN32)
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  printf("system=Windows\n");
  printf("page_size=%lu\n", (unsigned long)info.dwPageSize);
#else
  struct utsname name;
  if (uname(&name) == 0) {
    printf("system=%s\n", name.sysname);
    printf("release=%s\n", name.release);
    printf("machine=%s\n", name.machine);
  } else {
    printf("system=unknown\n");
  }
  printf("page_size=%ld\n", sysconf(_SC_PAGESIZE));
#endif
}

int main(void) {
  report_compiler();
  report_platform();
  printf("pointer_bytes=%zu\n", sizeof(void *));
  printf("c_standard=%ld\n", (long)__STDC_VERSION__);
  return 0;
}
