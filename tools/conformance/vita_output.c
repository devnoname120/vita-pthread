#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <psp2/kernel/clib.h>

#undef sysconf

static int pte_conformance_vemit(const char *format, va_list arguments)
{
    char buffer[2048];
    int result = vsnprintf(buffer, sizeof(buffer), format, arguments);

    if (result < 0)
        return result;
    (void)sceClibPrintf("%s", buffer);
    return result;
}

int pte_conformance_printf(const char *format, ...)
{
    va_list arguments;
    int result;

    va_start(arguments, format);
    result = pte_conformance_vemit(format, arguments);
    va_end(arguments);
    return result;
}

int pte_conformance_vprintf(const char *format, va_list arguments)
{
    return pte_conformance_vemit(format, arguments);
}

int pte_conformance_fprintf(FILE *stream, const char *format, ...)
{
    va_list arguments;
    int result;

    (void)stream;
    va_start(arguments, format);
    result = pte_conformance_vemit(format, arguments);
    va_end(arguments);
    return result;
}

int pte_conformance_puts(const char *text)
{
    return sceClibPrintf("%s\n", text);
}

int pte_conformance_fputs(const char *text, FILE *stream)
{
    (void)stream;
    return sceClibPrintf("%s", text);
}

int pte_conformance_putchar(int character)
{
    return sceClibPrintf("%c", character);
}

void pte_conformance_perror(const char *text)
{
    (void)sceClibPrintf("%s%s%s\n", text == NULL ? "" : text,
                        text == NULL || *text == '\0' ? "" : ": ",
                        strerror(errno));
}

int posix_memalign(void **result, size_t alignment, size_t size)
{
    void *allocation;

    if (alignment < sizeof(void *) || alignment % sizeof(void *) != 0U ||
        (alignment & (alignment - 1U)) != 0U)
        return EINVAL;
    allocation = memalign(alignment, size);
    if (allocation == NULL)
        return ENOMEM;
    *result = allocation;
    return 0;
}

long pte_conformance_vita_sysconf(int name)
{
#ifdef _SC_PAGE_SIZE
    if (name == _SC_PAGE_SIZE)
        return 4096L;
#endif
#ifdef _SC_PAGESIZE
    if (name == _SC_PAGESIZE)
        return 4096L;
#endif
#ifdef _SC_THREAD_STACK_MIN
    if (name == _SC_THREAD_STACK_MIN)
        return 32L * 1024L;
#endif
    return sysconf(name);
}
