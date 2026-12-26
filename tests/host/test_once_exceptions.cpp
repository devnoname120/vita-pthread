// std::call_once lets its callable throw through pthread_once.
#include <cstdio>

extern "C" {
struct pte_pthread_once {
    int state;
    void *semaphore;
    int numSemaphoreUsers;
    int done;
};
struct pte_cleanup {
    void (*routine)(void *);
    void *arg;
    struct pte_cleanup *prev;
};
int vpthread_once(struct pte_pthread_once *control, void (*routine)(void));
void pte_push_cleanup(struct pte_cleanup *cleanup, void (*routine)(void *),
                      void *argument);
struct pte_cleanup *pte_pop_cleanup(int execute);
int test_once_exceptions(void);
}

namespace {

int attempts;
int outer_runs;

void count_outer(void *)
{
    ++outer_runs;
}

void throwing_initializer()
{
    // Left behind by the exception, so pthread_once must unlink it as well.
    struct pte_cleanup abandoned;

    pte_push_cleanup(&abandoned, count_outer, nullptr);
    if (++attempts < 3)
        throw attempts;
    (void)pte_pop_cleanup(0);
}

}  // namespace

int test_once_exceptions()
{
    struct pte_pthread_once control = {0, nullptr, 0, 0};
    struct pte_cleanup outer;
    int caught = 0;

    pte_push_cleanup(&outer, count_outer, nullptr);
    for (int round = 0; round < 4; ++round) {
        try {
            if (vpthread_once(&control, throwing_initializer) != 0)
                return 1;
        } catch (int) {
            ++caught;
        }
    }
    if (pte_pop_cleanup(1) != &outer || caught != 2 || attempts != 3 ||
        outer_runs != 1) {
        std::fprintf(stderr, "once exceptions: caught %d attempts %d outer %d\n",
                     caught, attempts, outer_runs);
        return 1;
    }
    return 0;
}
