#include "test.h"

int pte_test_fail(const char *file, int line, const char *expr,
                  long long actual, long long expected)
{
    fprintf(stderr, "%s:%d: %s: got %lld, expected %lld\n",
            file, line, expr, actual, expected);
    return 1;
}

int test_foundation_suite(void)
{
    PTE_EXPECT_EQ(sizeof(uint32_t), 4);
    return 0;
}
