#ifndef PTE_CONFORMANCE_VITA_OUTPUT_H
#define PTE_CONFORMANCE_VITA_OUTPUT_H

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

int pte_conformance_printf(const char *format, ...)
    __attribute__((format(printf, 1, 2)));
int pte_conformance_vprintf(const char *format, va_list arguments)
    __attribute__((format(printf, 1, 0)));
int pte_conformance_fprintf(FILE *stream, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
int pte_conformance_puts(const char *text);
int pte_conformance_fputs(const char *text, FILE *stream);
int pte_conformance_putchar(int character);
void pte_conformance_perror(const char *text);
long pte_conformance_vita_sysconf(int name);

#define printf pte_conformance_printf
#define vprintf pte_conformance_vprintf
#define fprintf pte_conformance_fprintf
#define puts pte_conformance_puts
#define fputs pte_conformance_fputs
#define putchar pte_conformance_putchar
#define perror pte_conformance_perror
#define sysconf pte_conformance_vita_sysconf

#endif
