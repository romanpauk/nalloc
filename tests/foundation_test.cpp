#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
#error "The normal nalloc C++ target must not enable exceptions"
#endif

#if defined(__GXX_RTTI) || defined(_CPPRTTI)
#error "The normal nalloc C++ target must not enable RTTI"
#endif

static_assert(__cplusplus >= 201703L);
static_assert(sizeof(std::uintptr_t) == sizeof(void *));

TEST(Foundation, ProvidesExactWidthIntegerTypes) {
  EXPECT_EQ(sizeof(std::uint32_t), 4U);
  EXPECT_EQ(std::numeric_limits<std::uint32_t>::digits, 32);
  EXPECT_GE(std::numeric_limits<std::uintptr_t>::digits,
            std::numeric_limits<std::uint32_t>::digits);
}
