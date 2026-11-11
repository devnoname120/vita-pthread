#ifndef VITA_PTHREAD_BACKEND_HOST_TEST_H
#define VITA_PTHREAD_BACKEND_HOST_TEST_H

#include <stddef.h>

void pte_host_fail_next_thread_start(int error);
size_t pte_host_object_count(void);

#endif
