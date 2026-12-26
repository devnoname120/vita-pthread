#include "hardening.h"
#include "../stay_alive.h"

#include <errno.h>
#include <malloc.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#define PTE_DATA_DIRECTORY "ux0:data/pte-hardening"
#define PTE_LOG_PATH PTE_DATA_DIRECTORY "/results.log"
#define PTE_REQUEST_PATH PTE_DATA_DIRECTORY "/request.txt"
#define PTE_ALIVE_PATH PTE_DATA_DIRECTORY "/alive.txt"

static const struct pte_case *const pte_groups[] = {
    pte_uid_cases,     pte_static_cases, pte_time_cases,  pte_foreign_cases,
    pte_reent_cases,   pte_sched_cases,  pte_tsd_cases,   pte_cxx_cases,
    pte_extension_cases, pte_bench_cases, pte_final_cases,
};

static atomic_uint pte_case_serial;
static atomic_uint pte_case_deadline_s;
static const char *volatile pte_case_name = "startup";

void pte_log(const char *format, ...)
{
    char line[512];
    va_list arguments;
    int length;
    SceUID file;

    va_start(arguments, format);
    length = sceClibVsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0)
        return;
    if (length > (int)sizeof(line) - 1)
        length = (int)sizeof(line) - 1;
    (void)sceClibPrintf("%s", line);
    /* Reopen per line: a crash must not lose what was already reported. */
    file = sceIoOpen(PTE_LOG_PATH,
                     SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (file < 0)
        return;
    (void)sceIoWrite(file, line, (SceSize)length);
    (void)sceIoClose(file);
}

int pte_fail(const char *file, int line, const char *expression,
             long long actual, long long expected)
{
    const char *name = strrchr(file, '/');

    pte_log("FAIL %s:%d %s actual=%lld expected=%lld\n",
            name == NULL ? file : name + 1, line, expression, actual,
            expected);
    return 1;
}

uint64_t pte_now_us(void)
{
    return sceKernelGetProcessTimeWide();
}

void pte_sleep_us(uint32_t microseconds)
{
    (void)sceKernelDelayThread(microseconds);
}

struct timespec pte_deadline_us(clockid_t clock_id, int64_t offset_us)
{
    struct timespec value;
    int64_t total;

    (void)clock_gettime(clock_id, &value);
    total = (int64_t)value.tv_sec * 1000000 + value.tv_nsec / 1000 +
            offset_us;
    value.tv_sec = (time_t)(total / 1000000);
    value.tv_nsec = (long)(total % 1000000) * 1000;
    if (value.tv_nsec < 0) {
        --value.tv_sec;
        value.tv_nsec += 1000000000L;
    }
    return value;
}

size_t pte_heap_used(void)
{
    return (size_t)mallinfo().uordblks;
}

int pte_pin_self(int core)
{
    cpu_set_t set;

    CPU_ZERO(&set);
    CPU_SET(core, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

void pte_rendezvous_init(struct pte_rendezvous *point, unsigned int parties)
{
    point->parties = parties;
    __atomic_store_n(&point->arrived, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&point->generation, 0U, __ATOMIC_RELEASE);
}

void pte_rendezvous_wait(struct pte_rendezvous *point)
{
    unsigned int generation =
        __atomic_load_n(&point->generation, __ATOMIC_ACQUIRE);
    unsigned int spins = 0U;

    if (__atomic_add_fetch(&point->arrived, 1U, __ATOMIC_ACQ_REL) ==
        point->parties) {
        __atomic_store_n(&point->arrived, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&point->generation, generation + 1U,
                         __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&point->generation, __ATOMIC_ACQUIRE) ==
           generation) {
        __asm__ volatile("yield" ::: "memory");
        if (++spins == 4096U) {
            spins = 0U;
            (void)sceKernelDelayThread(10U);
        }
    }
}

/* Linker-wrapped kernel object accounting. */
static atomic_int pte_live_objects;

#define PTE_COUNT_CREATE(call)                                                \
    do {                                                                      \
        SceUID created = (call);                                              \
        if (created >= 0)                                                     \
            atomic_fetch_add_explicit(&pte_live_objects, 1,                   \
                                      memory_order_relaxed);                  \
        return created;                                                       \
    } while (0)

#define PTE_COUNT_DELETE(call)                                                \
    do {                                                                      \
        int deleted = (call);                                                 \
        if (deleted >= 0)                                                     \
            atomic_fetch_sub_explicit(&pte_live_objects, 1,                   \
                                      memory_order_relaxed);                  \
        return deleted;                                                       \
    } while (0)

SceUID __real_sceKernelCreateMutex(const char *, SceUInt, int,
                                   SceKernelMutexOptParam *);
SceUID __wrap_sceKernelCreateMutex(const char *name, SceUInt attr, int count,
                                   SceKernelMutexOptParam *option)
{
    PTE_COUNT_CREATE(__real_sceKernelCreateMutex(name, attr, count, option));
}
int __real_sceKernelDeleteMutex(SceUID);
int __wrap_sceKernelDeleteMutex(SceUID uid)
{
    PTE_COUNT_DELETE(__real_sceKernelDeleteMutex(uid));
}
SceUID __real_sceKernelCreateEventFlag(const char *, int, int,
                                       SceKernelEventFlagOptParam *);
SceUID __wrap_sceKernelCreateEventFlag(const char *name, int attr, int bits,
                                       SceKernelEventFlagOptParam *option)
{
    PTE_COUNT_CREATE(
        __real_sceKernelCreateEventFlag(name, attr, bits, option));
}
int __real_sceKernelDeleteEventFlag(SceUID);
int __wrap_sceKernelDeleteEventFlag(SceUID uid)
{
    PTE_COUNT_DELETE(__real_sceKernelDeleteEventFlag(uid));
}
SceUID __real_sceKernelCreateRWLock(const char *, SceUInt32,
                                    const SceKernelRWLockOptParam *);
SceUID __wrap_sceKernelCreateRWLock(const char *name, SceUInt32 attr,
                                    const SceKernelRWLockOptParam *option)
{
    PTE_COUNT_CREATE(__real_sceKernelCreateRWLock(name, attr, option));
}
int __real_sceKernelDeleteRWLock(SceUID);
int __wrap_sceKernelDeleteRWLock(SceUID uid)
{
    PTE_COUNT_DELETE(__real_sceKernelDeleteRWLock(uid));
}
SceUID __real_sceKernelCreateSema(const char *, SceUInt, int, int,
                                  SceKernelSemaOptParam *);
SceUID __wrap_sceKernelCreateSema(const char *name, SceUInt attr, int initial,
                                  int maximum, SceKernelSemaOptParam *option)
{
    PTE_COUNT_CREATE(
        __real_sceKernelCreateSema(name, attr, initial, maximum, option));
}
int __real_sceKernelDeleteSema(SceUID);
int __wrap_sceKernelDeleteSema(SceUID uid)
{
    PTE_COUNT_DELETE(__real_sceKernelDeleteSema(uid));
}
SceUID __real_sceKernelCreateThread(const char *, SceKernelThreadEntry, int,
                                    SceSize, SceUInt, int,
                                    const SceKernelThreadOptParam *);
SceUID __wrap_sceKernelCreateThread(const char *name,
                                    SceKernelThreadEntry entry, int priority,
                                    SceSize stack, SceUInt attr, int affinity,
                                    const SceKernelThreadOptParam *option)
{
    PTE_COUNT_CREATE(__real_sceKernelCreateThread(
        name, entry, priority, stack, attr, affinity, option));
}
int __real_sceKernelDeleteThread(SceUID);
int __wrap_sceKernelDeleteThread(SceUID uid)
{
    PTE_COUNT_DELETE(__real_sceKernelDeleteThread(uid));
}
int __real_sceKernelExitDeleteThread(int);
int __wrap_sceKernelExitDeleteThread(int status)
{
    int result;

    atomic_fetch_sub_explicit(&pte_live_objects, 1, memory_order_relaxed);
    result = __real_sceKernelExitDeleteThread(status);
    atomic_fetch_add_explicit(&pte_live_objects, 1, memory_order_relaxed);
    return result;
}

/* Whoever ends the process leaves a trace, so that a title that is simply gone
 * was ended from outside. */
int __real_sceKernelExitProcess(int);
int __wrap_sceKernelExitProcess(int status)
{
    pte_log("EXIT %d from 0x%08x, thread 0x%08x\n", status,
            (unsigned int)(uintptr_t)__builtin_return_address(0),
            (unsigned int)sceKernelGetThreadId());
    return __real_sceKernelExitProcess(status);
}

int pte_kernel_objects(void)
{
    return atomic_load_explicit(&pte_live_objects, memory_order_relaxed);
}

int pte_kernel_objects_settle(int expected, unsigned int timeout_ms)
{
    unsigned int step;

    for (step = 0U; step < timeout_ms; ++step) {
        if (pte_kernel_objects() <= expected)
            break;
        (void)sceKernelDelayThread(1000U);
    }
    return pte_kernel_objects();
}

static SceUID pte_main_thread;

/* Lets the host tell a crashed title from a slow case, and shows what the main
 * thread was doing. */
static void pte_heartbeat(unsigned int beat)
{
    SceKernelThreadInfo info;
    char text[128];
    SceUID file;
    int length;

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    (void)sceKernelGetThreadInfo(pte_main_thread, &info);
    length = sceClibSnprintf(
        text, sizeof(text),
        "beat %u: case %s, main thread status %d, wait type %d on 0x%08x",
        beat, pte_case_name, info.status, info.waitType,
        (unsigned int)info.waitId);
    file = sceIoOpen(PTE_ALIVE_PATH,
                     SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0)
        return;
    (void)sceIoWrite(file, text, (SceSize)length);
    (void)sceIoClose(file);
}

__attribute__((noreturn)) static int pte_watchdog(SceSize size,
                                                  void *argument)
{
    unsigned int serial = 0U;
    unsigned int elapsed = 0U;
    unsigned int beat = 0U;

    (void)size;
    (void)argument;
    for (;;) {
        unsigned int current;

        (void)sceKernelDelayThread(500000U);
        pte_heartbeat(++beat);
        pte_stay_awake();
        current = atomic_load_explicit(&pte_case_serial,
                                       memory_order_acquire);
        if (current != serial) {
            serial = current;
            elapsed = 0U;
            continue;
        }
        if (++elapsed >= 2U * atomic_load_explicit(&pte_case_deadline_s,
                                                   memory_order_acquire)) {
            pte_log("RESULT %s hang\n", pte_case_name);
            (void)sceKernelExitProcess(124);
        }
    }
}

struct pte_request {
    char filter[64];
    unsigned int run;
    unsigned int first;
};

static unsigned int pte_parse_number(char **cursor)
{
    unsigned int value = 0U;

    while (**cursor >= '0' && **cursor <= '9')
        value = value * 10U + (unsigned int)(*(*cursor)++ - '0');
    while (**cursor == ' ')
        ++*cursor;
    return value;
}

/* "<run id> <first index> [name prefix]", written by the host runner. */
static void pte_read_request(struct pte_request *request)
{
    char text[128];
    char *cursor = text;
    size_t length = 0U;
    SceUID file = sceIoOpen(PTE_REQUEST_PATH, SCE_O_RDONLY, 0);
    int count;

    memset(request, 0, sizeof(*request));
    if (file < 0)
        return;
    count = sceIoRead(file, text, sizeof(text) - 1U);
    (void)sceIoClose(file);
    if (count <= 0)
        return;
    text[count] = '\0';
    request->run = pte_parse_number(&cursor);
    request->first = pte_parse_number(&cursor);
    while (cursor[length] > ' ' && length < sizeof(request->filter) - 1U) {
        request->filter[length] = cursor[length];
        ++length;
    }
}

int main(void)
{
    struct pte_request request;
    unsigned int index = 0U;
    size_t group;
    SceUID watchdog;

    pte_main_thread = sceKernelGetThreadId();
    pte_show_screen();
    (void)sceIoMkdir(PTE_DATA_DIRECTORY, 0777);
    pte_read_request(&request);
    (void)sceIoRemove(PTE_LOG_PATH);
    pte_log("RUN %u\n", request.run);
    atomic_store_explicit(&pte_case_deadline_s, 30U, memory_order_release);
    watchdog = __real_sceKernelCreateThread(
        "pte-watchdog", pte_watchdog, 64, 0x10000U, 0U, 0, NULL);
    if (watchdog < 0 || sceKernelStartThread(watchdog, 0U, NULL) < 0) {
        pte_log("FATAL watchdog 0x%08x\n", (unsigned int)watchdog);
        (void)sceKernelExitProcess(1);
    }
    for (group = 0U; group < sizeof(pte_groups) / sizeof(pte_groups[0]);
         ++group) {
        const struct pte_case *test;

        for (test = pte_groups[group]; test->name != NULL; ++test, ++index) {
            uint64_t started;
            int result;

            if (index < request.first ||
                strncmp(test->name, request.filter,
                        strlen(request.filter)) != 0)
                continue;
            pte_case_name = test->name;
            atomic_store_explicit(&pte_case_deadline_s,
                                  test->timeout_seconds,
                                  memory_order_release);
            atomic_fetch_add_explicit(&pte_case_serial, 1U,
                                      memory_order_release);
            pte_log("START %u %s\n", index, test->name);
            started = pte_now_us();
            result = test->run();
            pte_log("RESULT %s %s ms=%llu\n", test->name,
                    result == 0 ? "pass" : "fail",
                    (unsigned long long)((pte_now_us() - started) / 1000U));
            /* Whatever a failed case leaked must not fail its successors;
             * the host runner relaunches at the next index. */
            if (result != 0)
                (void)sceKernelExitProcess(1);
        }
    }
    pte_log("DONE %u\n", index);
    (void)sceKernelExitProcess(0);
    return 0;
}
