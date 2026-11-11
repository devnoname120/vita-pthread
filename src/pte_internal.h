#ifndef VITA_PTHREAD_INTERNAL_H
#define VITA_PTHREAD_INTERNAL_H

#include "pte_backend.h"

#include <stdint.h>
#include <time.h>

int pte_timespec_validate(const struct timespec *value);
int pte_timespec_to_us_ceil(const struct timespec *value, uint64_t *result);
int pte_deadline_remaining(enum pte_os_clock clock_id,
                           const struct timespec *absolute,
                           uint64_t *remaining_us);
uint32_t pte_wait_chunk(uint64_t remaining_us);

int pte_map_thread_error(int os_error);
int pte_map_mutex_error(int os_error, int try_only);
int pte_map_wait_error(int os_error);
int pte_map_rwlock_error(int os_error, int try_only);

#endif
