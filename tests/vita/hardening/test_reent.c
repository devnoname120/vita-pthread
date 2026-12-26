/* newlib keeps per-thread state in a fixed 256-entry table. */
#include "hardening.h"

#include <errno.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/threadmgr.h>

enum {
    PTE_REENT_CYCLES = 5000,
    PTE_REENT_WAVE = 48,
    PTE_RAW_REENTS = 700
};

static void *pte_touch_newlib(void *argument)
{
    char text[96];
    char *cursor;
    char *save;
    void *block;
    int value = (int)(intptr_t)argument;

    errno = value;
    PTE_WORKER_CHECK(snprintf(text, sizeof(text), "%d,%.3f,%s", value,
                              (double)value / 7.0, "tail") > 0);
    cursor = strtok(text, ",");
    PTE_WORKER_CHECK(cursor != NULL && atoi(cursor) == value);
    PTE_WORKER_CHECK(strtok(NULL, ",") != NULL);
    cursor = strtok(NULL, ",");
    PTE_WORKER_CHECK(cursor != NULL && strcmp(cursor, "tail") == 0);
    PTE_WORKER_CHECK(strtok_r(cursor, "i", &save) != NULL);
    block = malloc(64U + (size_t)(value & 63));
    PTE_WORKER_CHECK(block != NULL);
    memset(block, value, 64U);
    free(block);
    (void)rand();
    pte_sleep_us(1U);
    PTE_WORKER_CHECK(errno == value);
    return NULL;
}

static int pte_test_churn(void)
{
    size_t heap = 0U;
    int cycle;

    for (cycle = 0; cycle < PTE_REENT_CYCLES; ++cycle) {
        pthread_t thread;
        void *result = NULL;

        /* Let allocator pools and one round of the table reach steady state. */
        if (cycle == 600)
            heap = pte_heap_used();
        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_touch_newlib,
                                    (void *)(intptr_t)(cycle + 1)),
                     0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_EQ((intptr_t)result, 0);
    }
    pte_log("  heap growth %d bytes over %d threads\n",
            (int)(pte_heap_used() - heap), PTE_REENT_CYCLES - 600);
    PTE_CHECK_RANGE((int)(pte_heap_used() - heap), -65536, 1024);
    return 0;
}

static int pte_test_waves(void)
{
    pthread_attr_t attr;
    int wave;

    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    for (wave = 0; wave < 40; ++wave) {
        pthread_t threads[PTE_REENT_WAVE];
        int index;

        for (index = 0; index < PTE_REENT_WAVE; ++index)
            PTE_CHECK_EQ(pthread_create(&threads[index], &attr,
                                        pte_touch_newlib,
                                        (void *)(intptr_t)(index + 1)),
                         0);
        for (index = 0; index < PTE_REENT_WAVE; ++index) {
            void *result = NULL;

            PTE_CHECK_EQ(pthread_join(threads[index], &result), 0);
            PTE_CHECK_EQ((intptr_t)result, 0);
        }
    }
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    return 0;
}

static int pte_raw_errno(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    /* newlib returns no state at all while it recycles a full table, so a
     * raw thread must probe before it dereferences. */
    if (__errno() != NULL && (uintptr_t)__errno() > 0x1000U)
        errno = 1;
    return 0;
}

/* Raw threads leak their newlib slots by design of the SDK.  A pthread that is
 * the first to touch newlib once the table is full must still start. */
static int pte_test_table_full(void)
{
    int cycle;

    for (cycle = 0; cycle < PTE_RAW_REENTS; ++cycle) {
        SceUID raw = sceKernelCreateThread("pte-raw", pte_raw_errno,
                                           0x10000100, 0x4000U, 0U, 0, NULL);
        pthread_t thread;
        void *result = NULL;

        PTE_CHECK_TRUE(raw >= 0);
        PTE_CHECK_TRUE(sceKernelStartThread(raw, 0U, NULL) >= 0);
        PTE_CHECK_TRUE(sceKernelWaitThreadEnd(raw, NULL, NULL) >= 0);
        PTE_CHECK_TRUE(sceKernelDeleteThread(raw) >= 0);
        if (cycle % 5 != 0 && cycle < 250)
            continue;
        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_touch_newlib,
                                    (void *)(intptr_t)(cycle + 1)),
                     0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_EQ((intptr_t)result, 0);
    }
    return 0;
}

const struct pte_case pte_reent_cases[] = {
    {"reent_churn", pte_test_churn, 120U},
    {"reent_waves", pte_test_waves, 60U},
    {"reent_table_full", pte_test_table_full, 60U},
    {NULL, NULL, 0U},
};
