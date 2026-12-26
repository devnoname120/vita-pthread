#ifndef PTE_VITA_STUB_SIGNAL_H
#define PTE_VITA_STUB_SIGNAL_H

typedef unsigned int sigset_t;

#define SIG_SETMASK 0
#define SIG_BLOCK 1
#define SIG_UNBLOCK 2

#define SIGKILL 9
#define SIGSTOP 17

#define sigemptyset(set) (*(set) = 0U, 0)
#define sigaddset(set, number) (*(set) |= 1U << (unsigned int)(number), 0)

#endif
