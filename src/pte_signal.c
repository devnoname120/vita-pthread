#include "pte_internal.h"

#include <errno.h>
#include <signal.h>

int PTE_API(pthread_kill)(pte_pthread_t thread, int signal_number)
{
    struct pte_thread *record;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    pte_thread_record_release(record);
    /* POSIX has the same error for invalid and for unsupported signals. */
    return signal_number == 0 ? 0 : EINVAL;
}

/*
 * Each thread has a mask, and new threads inherit it, but nothing more: the
 * Vita has no signals to hold back, and newlib's raise() calls the handler
 * without looking at the mask.  Programs mostly use this to save the mask
 * around some code and to put it back afterwards.
 */
int PTE_API(pthread_sigmask)(int how, const sigset_t *set, sigset_t *old_set)
{
    struct pte_thread *record = pte_thread_current_record();
    const unsigned char *change = (const unsigned char *)set;
    unsigned char *mask;
    sigset_t never;
    sigset_t previous;
    size_t index;

    if (record == NULL)
        return EAGAIN;
    if (set != NULL && how != SIG_BLOCK && how != SIG_UNBLOCK &&
        how != SIG_SETMASK)
        return EINVAL;
    previous = record->signal_mask;
    if (set != NULL) {
        /* These two cannot be blocked, and trying is not an error. */
        (void)sigemptyset(&never);
        (void)sigaddset(&never, SIGKILL);
        (void)sigaddset(&never, SIGSTOP);
        mask = (unsigned char *)&record->signal_mask;
        for (index = 0; index < sizeof(record->signal_mask); ++index) {
            unsigned int bits = mask[index];

            if (how == SIG_BLOCK)
                bits |= change[index];
            else if (how == SIG_UNBLOCK)
                bits &= ~(unsigned int)change[index];
            else
                bits = change[index];
            bits &= ~(unsigned int)((const unsigned char *)&never)[index];
            mask[index] = (unsigned char)bits;
        }
    }
    if (old_set != NULL)
        *old_set = previous;
    return 0;
}
