#pragma once

// Minimal check harness for this repository tests: every failed
// check increments a counter that becomes the process exit code.

#include <cstdio>
#include <string>

namespace zp_test {

inline int& failure_count() {
  static int value = 0;
  return value;
}
inline int& check_count() {
  static int value = 0;
  return value;
}
inline void report_failure(const char* file, int line, const char* expr) {
  ++failure_count();
  std::fprintf(stderr, "CHECK FAILED %s:%d: %s\n", file, line, expr);
}
inline int finish(const char* suite) {
  std::printf("%s: %d checks, %d failures\n", suite, check_count(),
              failure_count());
  return failure_count() == 0 ? 0 : 1;
}

}  // namespace zp_test

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++zp_test::check_count();                                             \
    if (!(cond)) zp_test::report_failure(__FILE__, __LINE__, #cond);      \
  } while (0)

#define CHECK_EQ_INT(actual, expected)                                    \
  do {                                                                    \
    ++zp_test::check_count();                                             \
    const long long zp_actual_ = static_cast<long long>(actual);          \
    const long long zp_expected_ = static_cast<long long>(expected);      \
    if (zp_actual_ != zp_expected_) {                                     \
      ++zp_test::failure_count();                                         \
      std::fprintf(stderr,                                                \
                   "CHECK FAILED %s:%d: %s == %lld, expected %lld\n",     \
                   __FILE__, __LINE__, #actual, zp_actual_, zp_expected_); \
    }                                                                     \
  } while (0)

#define CHECK_STREQ(actual, expected)                                     \
  do {                                                                    \
    ++zp_test::check_count();                                             \
    const std::string zp_actual_ = (actual);                              \
    const std::string zp_expected_ = (expected);                          \
    if (zp_actual_ != zp_expected_) {                                     \
      ++zp_test::failure_count();                                         \
      std::fprintf(stderr,                                                \
                   "CHECK FAILED %s:%d: %s == \"%s\", expected \"%s\"\n", \
                   __FILE__, __LINE__, #actual, zp_actual_.c_str(),      \
                   zp_expected_.c_str());                                 \
    }                                                                     \
  } while (0)