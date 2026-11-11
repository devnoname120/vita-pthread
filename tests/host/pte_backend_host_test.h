#ifndef VITA_PTHREAD_BACKEND_HOST_TEST_H
#define VITA_PTHREAD_BACKEND_HOST_TEST_H

#include <stddef.h>

void pte_host_fail_next_thread_start(int error);
size_t pte_host_object_count(void);
void pte_host_pause_next_event_wait(void);
int pte_host_event_wait_is_paused(void);
void pte_host_release_event_wait(void);
void pte_host_pause_next_cond_resolution(void);
int pte_host_cond_resolution_is_paused(void);
void pte_host_release_cond_resolution(void);

#endif
