/*
 * Runs many single-program tests on a console that has no debugger.
 *
 * Each upstream test is its own executable.  This file is linked into every
 * one of them: it records how the test ended and then replaces the process
 * with the next test, so one launch works through the whole list.  A test that
 * crashes breaks the chain; the host runner relaunches the title behind it.
 *
 * ux0:data/pte-upstream/request.txt holds "<run id> <first> <last>".
 */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "../../tests/vita/stay_alive.h"

#define PTE_CHAIN_DIRECTORY "ux0:data/pte-upstream"
#define PTE_CHAIN_LOG PTE_CHAIN_DIRECTORY "/results.log"
#define PTE_CHAIN_OUTPUT PTE_CHAIN_DIRECTORY "/output.log"

static void pte_chain_log(int flags, const char *format, ...)
{
    char line[256];
    va_list arguments;
    int length;
    SceUID file;

    va_start(arguments, format);
    length = sceClibVsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    file = sceIoOpen(PTE_CHAIN_LOG, SCE_O_WRONLY | SCE_O_CREAT | flags, 0666);
    if (file < 0 || length < 0)
        return;
    (void)sceIoWrite(file, line, (SceSize)length);
    (void)sceIoClose(file);
}

static void pte_chain_request(unsigned int numbers[3])
{
    char text[64];
    const char *cursor = text;
    SceUID file = sceIoOpen(PTE_CHAIN_DIRECTORY "/request.txt", SCE_O_RDONLY,
                            0);
    int length = file < 0 ? 0 : sceIoRead(file, text, sizeof(text) - 1U);
    int index;

    if (file >= 0)
        (void)sceIoClose(file);
    text[length < 0 ? 0 : length] = '\0';
    for (index = 0; index < 3; ++index) {
        numbers[index] = 0U;
        while (*cursor == ' ')
            ++cursor;
        while (*cursor >= '0' && *cursor <= '9')
            numbers[index] =
                numbers[index] * 10U + (unsigned int)(*cursor++ - '0');
    }
}

static _Noreturn void pte_chain_continue(unsigned int next)
{
    unsigned int numbers[3];
    char path[32];

    pte_chain_request(numbers);
    if (next <= numbers[2]) {
        (void)sceClibSnprintf(path, sizeof(path), "app0:t%03u.self", next);
        (void)sceAppMgrLoadExec(path, NULL, NULL);
        pte_chain_log(SCE_O_APPEND, "FATAL cannot load %s\n", path);
    } else {
        pte_chain_log(SCE_O_APPEND, "DONE %u\n", next);
    }
    (void)sceKernelExitProcess(0);
    for (;;)
        (void)sceKernelDelayThread(1000000U);
}

#ifdef PTE_CHAIN_LAUNCHER

int main(void)
{
    unsigned int numbers[3];

    pte_show_screen();
    pte_stay_awake();
    (void)sceIoMkdir(PTE_CHAIN_DIRECTORY, 0777);
    pte_chain_request(numbers);
    pte_chain_log(SCE_O_TRUNC, "RUN %u\n", numbers[0]);
    pte_chain_continue(numbers[1]);
}

#else

/* Zephyr's threads_base/src/pthread.c calls sched_yield 192,000 times, which
 * takes more than a minute because the kernel's shortest delay is 370 us. */
enum { PTE_CHAIN_TIMEOUT_SECONDS = 120 };

static atomic_int pte_chain_ended;

static _Noreturn void pte_chain_end(const char *result, int code)
{
    if (atomic_exchange(&pte_chain_ended, 1) != 0) {
        for (;;)
            (void)sceKernelDelayThread(1000000U);
    }
    pte_chain_log(SCE_O_APPEND, "RESULT %d %s %d %s\n", PTE_CHAIN_INDEX,
                  result, code, PTE_CHAIN_ID);
    pte_chain_continue(PTE_CHAIN_INDEX + 1U);
}

static int pte_chain_watchdog(SceSize size, void *argument)
{
    int second;

    (void)size;
    (void)argument;
    for (second = 0; second < PTE_CHAIN_TIMEOUT_SECONDS; ++second) {
        pte_stay_awake();
        (void)sceKernelDelayThread(1000000U);
    }
    pte_chain_end("timeout", 124);
}

/* newlib's exit() ends here, after atexit handlers and static destructors. */
_Noreturn void __wrap__exit(int code)
{
    pte_chain_end(code == 0 ? "pass" : "fail", code);
}

_Noreturn void __wrap_abort(void)
{
    pte_chain_end("fail", 134);
}

int __real_main(int argc, char **argv);

int __wrap_main(int argc, char **argv)
{
    SceUID watchdog;

    pte_show_screen();
    pte_chain_log(SCE_O_APPEND, "START %d %s\n", PTE_CHAIN_INDEX,
                  PTE_CHAIN_ID);
    watchdog = sceKernelCreateThread("pte-chain-watchdog", pte_chain_watchdog,
                                     64, 0x10000U, 0U, 0, NULL);
    if (watchdog < 0 || sceKernelStartThread(watchdog, 0U, NULL) < 0)
        pte_chain_end("fail", 125);
    /* Unbuffered, so that a crash keeps the last message. */
    (void)freopen(PTE_CHAIN_OUTPUT, "a", stdout);
    (void)freopen(PTE_CHAIN_OUTPUT, "a", stderr);
    (void)setvbuf(stdout, NULL, _IONBF, 0U);
    (void)setvbuf(stderr, NULL, _IONBF, 0U);
    printf("\n== %s\n", PTE_CHAIN_ID);
    exit(__real_main(argc, argv));
}

#endif
