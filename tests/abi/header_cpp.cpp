#include <semaphore.h>
#include <sched.h>
#include <pthread.h>

static_assert(sizeof(pthread_t) == 4, "pthread_t ABI");
static_assert(sizeof(pthread_once_t) == 16, "pthread_once_t ABI");
static_assert(sizeof(cpu_set_t) == 4, "cpu_set_t ABI");
static_assert(sizeof(pte_cleanup_t) == 3 * sizeof(void *),
              "cleanup node ABI");
static_assert(__builtin_offsetof(pte_cleanup_t, routine) == 0,
              "cleanup callback ABI");
static_assert(__builtin_offsetof(pte_cleanup_t, arg) == sizeof(void *),
              "cleanup argument ABI");
static_assert(__builtin_offsetof(pte_cleanup_t, prev) == 2 * sizeof(void *),
              "cleanup link ABI");
static_assert(PTHREAD_CANCEL_ASYNCHRONOUS == 0, "cancel type ABI");
static_assert(PTHREAD_CANCEL_DEFERRED == 1, "cancel type ABI");
static_assert(_GTHREAD_USE_MUTEX_INIT_FUNC == 1, "gthread integration ABI");

pthread_mutex_t pte_abi_cpp_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t pte_abi_cpp_cond = PTHREAD_COND_INITIALIZER;
pthread_rwlock_t pte_abi_cpp_rwlock = PTHREAD_RWLOCK_INITIALIZER;
pthread_spinlock_t pte_abi_cpp_spin = PTHREAD_SPINLOCK_INITIALIZER;
pthread_once_t pte_abi_cpp_once = PTHREAD_ONCE_INIT;

static void pte_abi_cpp_cleanup(void *value)
{
    (void)value;
}

int pte_abi_header_cpp()
{
    int (*create_fn)(pthread_t *, const pthread_attr_t *,
                     void *(*)(void *), void *) = pthread_create;
    int (*sem_open_fn)(const char *, int, mode_t, unsigned int) = sem_open;

    (void)create_fn;
    (void)sem_open_fn;
    pthread_cleanup_push(pte_abi_cpp_cleanup, nullptr);
    pthread_cleanup_push(pte_abi_cpp_cleanup, nullptr);
    pthread_cleanup_pop(0);
    pthread_cleanup_pop(1);
    return 0;
}
