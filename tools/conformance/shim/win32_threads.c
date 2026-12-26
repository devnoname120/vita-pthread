/*
 * The few Win32 calls with which pthreads4w and winpthreads test threads that
 * their library did not create.  Here these are raw SCE threads, or threads of
 * the host backend.
 */
#include "win32_tests.h"

#if defined(__vita__)

#include <psp2/kernel/threadmgr.h>

typedef SceUID raw_thread;

static raw_thread raw_create(int (*entry)(SceSize, void *))
{
    return sceKernelCreateThread("raw", entry, 0x10000100, 0x10000, 0, 0,
                                 NULL);
}

static int raw_start(raw_thread thread, size_t size, void *argument)
{
    return sceKernelStartThread(thread, size, argument);
}

static int raw_wait(raw_thread thread, int *status, unsigned int *timeout)
{
    return sceKernelWaitThreadEnd(thread, status, timeout);
}

static int raw_delete(raw_thread thread)
{
    return sceKernelDeleteThread(thread);
}

void Sleep(DWORD milliseconds)
{
    (void)sceKernelDelayThread((SceUInt)milliseconds * 1000U);
}

#else

#include "pte_backend.h"

typedef pte_os_uid_t raw_thread;
typedef size_t SceSize;

static raw_thread raw_create(int (*entry)(SceSize, void *))
{
    return pte_os_thread_create("raw", entry, 160, 0x20000, 0U, 0);
}

static int raw_start(raw_thread thread, size_t size, void *argument)
{
    return pte_os_thread_start(thread, size, argument);
}

static int raw_wait(raw_thread thread, int *status, unsigned int *timeout)
{
    return pte_os_thread_wait(thread, status, timeout);
}

static int raw_delete(raw_thread thread)
{
    return pte_os_thread_delete(thread);
}

void Sleep(DWORD milliseconds)
{
    (void)pte_os_delay_us((uint32_t)milliseconds * 1000U);
}

#endif

struct raw_start_arguments {
    unsigned int (*start)(void *);
    void *argument;
};

static int raw_main(SceSize size, void *data)
{
    struct raw_start_arguments arguments;

    (void)size;
    memcpy(&arguments, data, sizeof(arguments));
    return (int)arguments.start(arguments.argument);
}

uintptr_t _beginthreadex(void *security, unsigned int stack_size,
                         unsigned int (*start)(void *), void *argument,
                         unsigned int flags, unsigned int *identifier)
{
    struct raw_start_arguments arguments = {start, argument};
    raw_thread thread = raw_create(raw_main);

    (void)security;
    (void)stack_size;
    (void)flags;
    if (thread < 0 || raw_start(thread, sizeof(arguments), &arguments) < 0)
        return 0U;
    if (identifier != NULL)
        *identifier = (unsigned int)thread;
    return (uintptr_t)thread;
}

DWORD WaitForSingleObject(HANDLE thread, DWORD milliseconds)
{
    unsigned int timeout = (unsigned int)milliseconds * 1000U;
    int status;

    return raw_wait((raw_thread)(uintptr_t)thread, &status,
                    milliseconds == INFINITE ? NULL : &timeout) < 0
               ? WAIT_TIMEOUT
               : WAIT_OBJECT_0;
}

BOOL GetExitCodeThread(HANDLE thread, LPDWORD code)
{
    unsigned int timeout = 1000000U;
    int status = 0;

    if (raw_wait((raw_thread)(uintptr_t)thread, &status, &timeout) < 0)
        return FALSE;
    *code = (unsigned int)status;
    return TRUE;
}

BOOL CloseHandle(HANDLE thread)
{
    return raw_delete((raw_thread)(uintptr_t)thread) >= 0;
}
