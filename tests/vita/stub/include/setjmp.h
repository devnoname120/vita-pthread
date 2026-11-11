#ifndef PTE_VITA_STUB_SETJMP_H
#define PTE_VITA_STUB_SETJMP_H

typedef struct pte_vita_stub_jmp_buf {
    long state[32];
} jmp_buf[1];

int setjmp(jmp_buf environment);
_Noreturn void longjmp(jmp_buf environment, int value);

#endif
