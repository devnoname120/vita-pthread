#ifndef PTE_VITA_HARDENING_H
#define PTE_VITA_HARDENING_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Vita-only hardening suite.  Every case runs in one process and reports to
 * ux0:data/pte-hardening/results.log, so a retail console without a TTY can be
 * driven over FTP.  A case that crashes or hangs is recorded by the host
 * runner, which relaunches the title at the next case.
 */

struct pte_case {
    const char *name;
    int (*run)(void);
    unsigned int timeout_seconds;
};

void pte_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
int pte_fail(const char *file, int line, const char *expression,
             long long actual, long long expected);

#define PTE_CHECK_EQ(actual_expression, expected_expression)                  \
    do {                                                                      \
        long long pte_actual_ = (long long)(actual_expression);               \
        long long pte_expected_ = (long long)(expected_expression);           \
        if (pte_actual_ != pte_expected_)                                     \
            return pte_fail(__FILE__, __LINE__, #actual_expression,           \
                            pte_actual_, pte_expected_);                      \
    } while (0)

#define PTE_CHECK_TRUE(expression)                                            \
    do {                                                                      \
        if (!(expression))                                                    \
            return pte_fail(__FILE__, __LINE__, #expression, 0, 1);           \
    } while (0)

/* Logs the measured value on failure, for bounds rather than equalities. */
#define PTE_CHECK_RANGE(value_expression, low_expression, high_expression)    \
    do {                                                                      \
        long long pte_value_ = (long long)(value_expression);                 \
        if (pte_value_ < (long long)(low_expression))                         \
            return pte_fail(__FILE__, __LINE__, #value_expression " (low)",   \
                            pte_value_, (long long)(low_expression));         \
        if (pte_value_ > (long long)(high_expression))                        \
            return pte_fail(__FILE__, __LINE__, #value_expression " (high)",  \
                            pte_value_, (long long)(high_expression));        \
    } while (0)

/* A failure inside a worker is carried back through its return value. */
#define PTE_WORKER_CHECK(expression)                                          \
    do {                                                                      \
        if (!(expression)) {                                                  \
            (void)pte_fail(__FILE__, __LINE__, #expression, 0, 1);            \
            return (void *)(intptr_t)__LINE__;                                \
        }                                                                     \
    } while (0)

uint64_t pte_now_us(void);
void pte_sleep_us(uint32_t microseconds);
struct timespec pte_deadline_us(clockid_t clock_id, int64_t offset_us);

/* Kernel objects created minus deleted, counted by the linker-wrapped SCE
 * calls.  This is exact, so a one-object leak fails without exhausting the
 * kernel first. */
int pte_kernel_objects(void);
int pte_kernel_objects_settle(int expected, unsigned int timeout_ms);
size_t pte_heap_used(void);
int pte_pin_self(int core);

/* Spinning rendezvous for threads that each own a core. */
struct pte_rendezvous {
    unsigned int parties;
    unsigned int arrived;
    unsigned int generation;
};
void pte_rendezvous_init(struct pte_rendezvous *point, unsigned int parties);
void pte_rendezvous_wait(struct pte_rendezvous *point);

extern const struct pte_case pte_uid_cases[];
extern const struct pte_case pte_static_cases[];
extern const struct pte_case pte_time_cases[];
extern const struct pte_case pte_foreign_cases[];
extern const struct pte_case pte_reent_cases[];
extern const struct pte_case pte_sched_cases[];
extern const struct pte_case pte_tsd_cases[];
extern const struct pte_case pte_cxx_cases[];
extern const struct pte_case pte_extension_cases[];
extern const struct pte_case pte_bench_cases[];
extern const struct pte_case pte_final_cases[];

#ifdef __cplusplus
}
#endif

#endif
