/* What the Open POSIX tests expect of the C library and newlib lacks. */
#ifndef PTE_SHIM_OPEN_POSIX_VITA_H
#define PTE_SHIM_OPEN_POSIX_VITA_H

#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <signal.h>
#include <stddef.h>
#include <unistd.h>

#include <psp2/kernel/threadmgr.h>

#ifndef NAME_MAX
/* Not a macro: one test has a variable of this name. */
enum { NAME_MAX = 255 };
#endif

static inline int pte_test_memalign(void **result, size_t alignment,
                                    size_t size)
{
    void *memory = memalign(alignment, size);

    if (memory == NULL)
        return ENOMEM;
    *result = memory;
    return 0;
}
#define posix_memalign pte_test_memalign
#define getpagesize() 4096

static inline long pte_test_sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE:
        return 4096L;
    case _SC_THREAD_STACK_MIN:
        return 32L * 1024L;
    case _SC_CLOCK_SELECTION:
    case _SC_MONOTONIC_CLOCK:
    case _SC_THREAD_ATTR_STACKADDR:
    case _SC_THREAD_ATTR_STACKSIZE:
        return 200809L;
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF:
        return 3L;
    default:
        return -1L;
    }
}
#define sysconf pte_test_sysconf

/* Many tests use SIGALRM to notice that they are stuck, or that a thread still
 * waits as it should.  Its handler runs on a thread of its own here.  Tests
 * that need any other signal do not link. */
static void (*pte_test_alarm_handler)(int);
static unsigned int pte_test_alarm_count;

static int pte_test_alarm_thread(SceSize size, void *argument)
{
    unsigned int *alarm = argument;

    (void)size;
    (void)sceKernelDelayThread(alarm[1] * 1000000U);
    if (__atomic_load_n(&pte_test_alarm_count, __ATOMIC_SEQ_CST) == alarm[0]) {
        if (pte_test_alarm_handler == NULL)
            _exit(128 + SIGALRM);
        pte_test_alarm_handler(SIGALRM);
    }
    return sceKernelExitDeleteThread(0);
}

static inline unsigned int pte_test_alarm(unsigned int seconds)
{
    unsigned int alarm[2] = {
        __atomic_add_fetch(&pte_test_alarm_count, 1, __ATOMIC_SEQ_CST), seconds};

    if (seconds != 0) {
        SceUID thread = sceKernelCreateThread(
            "alarm", pte_test_alarm_thread, 0x40, 0x10000, 0, 0, NULL);

        if (thread < 0 ||
            sceKernelStartThread(thread, sizeof(alarm), alarm) < 0)
            _exit(127);
    }
    return 0;
}
#define alarm pte_test_alarm

int pte_test_only_sigalrm(void);
#define sigaction(number, new_action, old_action)                              \
    ((number) == SIGALRM                                                       \
         ? (pte_test_alarm_handler = (new_action)->sa_handler, 0)              \
         : pte_test_only_sigalrm())
#define signal(number, handler)                                                \
    ((number) == SIGALRM ? (pte_test_alarm_handler = (handler), (_sig_func_ptr)0) \
                         : signal(number, handler))

#endif
