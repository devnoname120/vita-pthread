#ifndef VITA_PTHREAD_STUB_SYS_TIMEB_H
#define VITA_PTHREAD_STUB_SYS_TIMEB_H

#include <time.h>

struct timeb {
    time_t time;
    unsigned short millitm;
    short timezone;
    short dstflag;
};

#endif
