#ifndef PTE_ABI_SYS_TIMEB_H
#define PTE_ABI_SYS_TIMEB_H

#include <time.h>

struct timeb {
    time_t time;
    unsigned short millitm;
    short timezone;
    short dstflag;
};

#endif
