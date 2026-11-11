#define PTHREAD_DESTRUCTOR_ITERATIONS 31
#define PTHREAD_KEYS_MAX 32
#define PTHREAD_STACK_MIN 33
#define PTHREAD_THREADS_MAX 34
#define SEM_NSEMS_MAX 35
#define SEM_VALUE_MAX 36

#include <pthread.h>
#include <semaphore.h>

_Static_assert(PTHREAD_DESTRUCTOR_ITERATIONS == 4,
               "pthread destructor limit ABI");
_Static_assert(PTHREAD_KEYS_MAX == 128, "pthread key limit ABI");
_Static_assert(PTHREAD_STACK_MIN == 32 * 1024,
               "pthread stack limit ABI");
_Static_assert(PTHREAD_THREADS_MAX == 2019, "pthread thread limit ABI");
_Static_assert(SEM_NSEMS_MAX == 1024, "semaphore count limit ABI");
_Static_assert(SEM_VALUE_MAX == 32767, "semaphore value limit ABI");

int pte_abi_header_predefined(void)
{
    return 0;
}
