#include <zephyr/ztest.h>

struct ztest_case *ztest_cases;
struct ztest_suite *ztest_suites;
jmp_buf ztest_skip_point;

/* Only cases that are left out call these. */
int zephyr_to_posix_priority(int priority, int *policy)
{
    *policy = SCHED_OTHER;
    return priority;
}

int posix_to_zephyr_priority(int priority, int policy)
{
    (void)policy;
    return priority;
}

static const char *volatile ztest_running = "";

_Noreturn void ztest_failed(const char *file, int line, const char *text,
                            long long actual, long long expected)
{
    printf("%s: %s:%d: %s: got %lld, expected %lld\n", ztest_running, file,
           line, text, actual, expected);
    exit(1);
}

int main(void)
{
    struct ztest_case *test;
    int count = 0;

    for (test = ztest_cases; test != NULL; test = test->next) {
        struct ztest_suite *suite = ztest_suites;

        while (suite != NULL && strcmp(suite->name, test->suite) != 0)
            suite = suite->next;
#ifdef PTE_ZTEST_SKIP
        if (strstr(PTE_ZTEST_SKIP, test->name) != NULL)
            continue;
#endif
        ztest_running = test->name;
        printf("- %s\n", test->name);
        (void)fflush(stdout);
        if (setjmp(ztest_skip_point) == 0) {
            if (suite != NULL && suite->before != NULL)
                suite->before(NULL);
            test->run();
        } else {
            printf("%s: skipped itself\n", test->name);
        }
        if (suite != NULL && suite->after != NULL)
            suite->after(NULL);
        ++count;
    }
    printf("%d cases\n", count);
    return count == 0;
}
