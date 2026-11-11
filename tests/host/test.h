#ifndef VITA_PTHREAD_TEST_H
#define VITA_PTHREAD_TEST_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int pte_test_fail(const char *file, int line, const char *expr,
                  long long actual, long long expected);

#define PTE_EXPECT_EQ(actual, expected)                                      \
    do {                                                                     \
        long long pte_actual_ = (long long)(actual);                          \
        long long pte_expected_ = (long long)(expected);                      \
        if (pte_actual_ != pte_expected_)                                     \
            return pte_test_fail(__FILE__, __LINE__, #actual,                 \
                                 pte_actual_, pte_expected_);                  \
    } while (0)

#define PTE_EXPECT_TRUE(expr)                                                 \
    do {                                                                     \
        if (!(expr))                                                          \
            return pte_test_fail(__FILE__, __LINE__, #expr, 0, 1);            \
    } while (0)

#endif
