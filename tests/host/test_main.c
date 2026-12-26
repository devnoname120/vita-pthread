#include "test.h"

#include <stdio.h>
#include <string.h>

int test_foundation_suite(void);
int test_backend_suite(void);
int test_barrier_suite(void);
int test_cancel_suite(void);
int test_cond_suite(void);
int test_extensions_suite(void);
int test_hardening_suite(void);
int test_mutex_suite(void);
int test_once_suite(void);
int test_registry_suite(void);
int test_rwlock_suite(void);
int test_sched_suite(void);
int test_sem_race_stress(void);
int test_sem_suite(void);
int test_stress_suite(void);
int test_thread_suite(void);
int test_time_suite(void);
int test_tsd_suite(void);

struct test_suite {
    const char *name;
    int (*run)(void);
};

static const struct test_suite test_suites[] = {
    {"foundation", test_foundation_suite},
    {"backend", test_backend_suite},
    {"registry", test_registry_suite},
    {"thread", test_thread_suite},
    {"cancel", test_cancel_suite},
    {"mutex", test_mutex_suite},
    {"cond", test_cond_suite},
    {"rwlock", test_rwlock_suite},
    {"sched", test_sched_suite},
    {"sem", test_sem_suite},
    {"barrier", test_barrier_suite},
    {"once", test_once_suite},
    {"tsd", test_tsd_suite},
    {"time", test_time_suite},
    {"extensions", test_extensions_suite},
    {"hardening", test_hardening_suite},
    {"stress", test_stress_suite},
};

static int run_all_suites(void)
{
    size_t index;

    for (index = 0; index < sizeof(test_suites) / sizeof(test_suites[0]);
         ++index) {
        int result = test_suites[index].run();

        if (result != 0)
            return result;
    }
    return 0;
}

int main(int argc, char **argv)
{
    size_t index;

    if (argc == 1)
        return run_all_suites();
    if (argc == 2) {
        if (strcmp(argv[1], "sem-race") == 0)
            return test_sem_race_stress();
        for (index = 0; index < sizeof(test_suites) / sizeof(test_suites[0]);
             ++index) {
            if (strcmp(argv[1], test_suites[index].name) == 0)
                return test_suites[index].run();
        }
    }
    fprintf(stderr, "usage: %s [suite]\n", argv[0]);
    return 2;
}
