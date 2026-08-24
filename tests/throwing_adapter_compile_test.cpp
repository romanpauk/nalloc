#if !defined(__cpp_exceptions) && !defined(_CPPUNWIND)
#error "The throwing adapter target must enable exceptions"
#endif

int nalloc_throwing_adapter_compile_probe(bool should_throw) {
  try {
    if (should_throw) {
      throw 17;
    }
  } catch (int value) {
    return value;
  }
  return 0;
}
