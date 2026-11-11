#include <stdatomic.h>
#include <stddef.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#ifndef PTE_CONFORMANCE_TEST_ID
#error PTE_CONFORMANCE_TEST_ID is required
#endif

#ifndef PTE_CONFORMANCE_WATCHDOG_STEPS
#error PTE_CONFORMANCE_WATCHDOG_STEPS is required
#endif

#if defined(PTE_CONFORMANCE_ENTRY_TEST_MAIN)
int test_main(int argc, char **argv);
#elif defined(PTE_CONFORMANCE_ENTRY_MAIN)
int pte_conformance_external_main(void);
#else
#error A conformance entry style is required
#endif

static atomic_int pte_conformance_finished;

static int pte_conformance_watchdog(size_t argument_size,
                                    void *argument_block)
{
    unsigned int step;

    (void)argument_size;
    (void)argument_block;
    for (step = 0U; step < PTE_CONFORMANCE_WATCHDOG_STEPS; ++step) {
        if (atomic_load_explicit(&pte_conformance_finished,
                                 memory_order_acquire) != 0)
            return 0;
        (void)sceKernelDelayThread(100000U);
    }
    (void)sceClibPrintf("PTECONF WATCHDOG %s\n",
                        PTE_CONFORMANCE_TEST_ID);
    (void)sceKernelExitProcess(124);
    return 124;
}

int main(void)
{
    SceUID watchdog;
    int watchdog_status = 0;
    int result;

    atomic_init(&pte_conformance_finished, 0);
    (void)sceClibPrintf("PTECONF START %s\n", PTE_CONFORMANCE_TEST_ID);
    watchdog = sceKernelCreateThread(
        "pte-conformance-watchdog", pte_conformance_watchdog,
        128, 64U * 1024U, 0U,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    if (watchdog < 0) {
        (void)sceClibPrintf("PTECONF HARNESS %s watchdog-create=%d\n",
                            PTE_CONFORMANCE_TEST_ID, watchdog);
        return 125;
    }
    result = sceKernelStartThread(watchdog, 0U, NULL);
    if (result < 0) {
        (void)sceClibPrintf("PTECONF HARNESS %s watchdog-start=%d\n",
                            PTE_CONFORMANCE_TEST_ID, result);
        (void)sceKernelDeleteThread(watchdog);
        return 125;
    }

#if defined(PTE_CONFORMANCE_ENTRY_TEST_MAIN)
    result = test_main(0, NULL);
#else
    result = pte_conformance_external_main();
#endif
    atomic_store_explicit(&pte_conformance_finished, 1,
                          memory_order_release);
    (void)sceKernelWaitThreadEnd(watchdog, &watchdog_status, NULL);
    (void)sceKernelDeleteThread(watchdog);
    (void)sceClibPrintf("PTECONF RESULT %s %d\n",
                        PTE_CONFORMANCE_TEST_ID, result);
    return result;
}
