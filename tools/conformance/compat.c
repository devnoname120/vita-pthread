#include <unistd.h>

#undef sysconf

long pte_conformance_sysconf(int name)
{
    switch (name) {
#ifdef _SC_THREAD_PROCESS_SHARED
    case _SC_THREAD_PROCESS_SHARED:
        return -1;
#endif
#ifdef _SC_THREAD_PRIORITY_SCHEDULING
    case _SC_THREAD_PRIORITY_SCHEDULING:
        return -1;
#endif
#ifdef _SC_PRIORITY_SCHEDULING
    case _SC_PRIORITY_SCHEDULING:
        return -1;
#endif
#ifdef _SC_THREAD_CPUTIME
    case _SC_THREAD_CPUTIME:
        return -1;
#endif
#ifdef _SC_CPUTIME
    case _SC_CPUTIME:
        return -1;
#endif
#ifdef _SC_THREAD_STACK_MIN
    case _SC_THREAD_STACK_MIN:
        return 32L * 1024L;
#endif
#ifdef _SC_CLOCK_SELECTION
    case _SC_CLOCK_SELECTION:
        return 200809L;
#endif
#ifdef _SC_MONOTONIC_CLOCK
    case _SC_MONOTONIC_CLOCK:
        return 200809L;
#endif
    default:
        return sysconf(name);
    }
}
