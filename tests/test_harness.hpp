#pragma once

#include <cmath>
#include <cstdio>

namespace ktm::test {

inline int g_tests_run = 0;
inline int g_tests_failed = 0;
inline int g_current_failures = 0;

inline void record_failure(const char* file, int line, const char* expr) {
    ++g_current_failures;
    std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, expr);
}

#define KTM_EXPECT_TRUE(cond)                                             \
    do {                                                                  \
        if (!(cond)) {                                                    \
            ::ktm::test::record_failure(__FILE__, __LINE__, #cond);       \
        }                                                                 \
    } while (false)

#define KTM_EXPECT_FALSE(cond) KTM_EXPECT_TRUE(!(cond))

#define KTM_EXPECT_EQ(a, b)                                               \
    do {                                                                  \
        if (!((a) == (b))) {                                              \
            ::ktm::test::record_failure(__FILE__, __LINE__, #a " == " #b);\
        }                                                                 \
    } while (false)

#define KTM_EXPECT_NE(a, b)                                               \
    do {                                                                  \
        if (!((a) != (b))) {                                              \
            ::ktm::test::record_failure(__FILE__, __LINE__, #a " != " #b);\
        }                                                                 \
    } while (false)

#define KTM_EXPECT_GE(a, b)                                               \
    do {                                                                  \
        if (!((a) >= (b))) {                                              \
            ::ktm::test::record_failure(__FILE__, __LINE__, #a " >= " #b);\
        }                                                                 \
    } while (false)

#define KTM_EXPECT_LE(a, b)                                               \
    do {                                                                  \
        if (!((a) <= (b))) {                                              \
            ::ktm::test::record_failure(__FILE__, __LINE__, #a " <= " #b);\
        }                                                                 \
    } while (false)

#define KTM_EXPECT_NEAR(a, b, eps)                                        \
    do {                                                                  \
        if (std::fabs(static_cast<double>(a) - static_cast<double>(b)) >  \
            static_cast<double>(eps)) {                                   \
            ::ktm::test::record_failure(__FILE__, __LINE__,               \
                                        "|" #a " - " #b "| <= " #eps);    \
        }                                                                 \
    } while (false)

template <typename Fn>
inline void run_test(const char* name, Fn&& fn) {
    ++g_tests_run;
    g_current_failures = 0;
    std::printf("[RUN ] %s\n", name);
    fn();
    if (g_current_failures == 0) {
        std::printf("[PASS] %s\n", name);
    } else {
        ++g_tests_failed;
        std::printf("[FAIL] %s (%d assertion(s) failed)\n", name, g_current_failures);
    }
}

inline int summarize_tests() {
    std::printf("\nSummary: %d/%d tests passed.\n", g_tests_run - g_tests_failed, g_tests_run);
    return (g_tests_failed == 0) ? 0 : 1;
}

} // namespace ktm::test
