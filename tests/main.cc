#include "cases.h"

#include <gtest/gtest.h>

#include <cstdlib>

class CScenario : public testing::Test {
public:
  explicit CScenario(void (*run)()) : run_(run) {}

private:
  // GoogleTest's process-assertion macro supplies the control flow counted
  // here. NOLINTNEXTLINE(readability-function-cognitive-complexity)
  void TestBody() override {
    // C17 atomics stay in C. A fatal check in any worker fails this scenario;
    // re-exec isolates each case and leaves GoogleTest able to run the rest.
    ASSERT_EXIT(
        {
          run_();
          std::exit(EXIT_SUCCESS);
        },
        testing::ExitedWithCode(EXIT_SUCCESS), "");
  }
  void (*run_)();
};

int main(int argc, char **argv) {
  testing::InitGoogleTest(&argc, argv);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  for (size_t i = 0; i < na_test_count; ++i) {
    auto run = na_tests[i].run;
    testing::RegisterTest(NALLOC_TEST_SUITE, na_tests[i].name, nullptr, nullptr,
                          __FILE__, __LINE__,
                          [run] { return new CScenario(run); });
  }
  return RUN_ALL_TESTS();
}
