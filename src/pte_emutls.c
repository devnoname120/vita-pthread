#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * _Thread_local and C++ thread_local.
 *
 * VitaSDK's GCC has no native TLS and lowers every access to a call to
 * __emutls_get_address.  Its libgcc provides that function without thread
 * support, which makes "thread-local" variables plain globals shared by the
 * whole process.  This implementation gives each thread its own copy.
 *
 * The definitions are weak: they satisfy the reference when this library
 * precedes libgcc on the link line, and never clash with libgcc's own.
 */
#if defined(PTE_HOST_TEST)
#define PTE_EMUTLS_API(name) vemutls_##name
#else
#define PTE_EMUTLS_API(name) \
    __attribute__((weak)) __emutls_##name
#endif

static uintptr_t pte_emutls_count;
static struct pte_tiny_lock pte_emutls_guard;

/* Assigns the variable its number on first use by any thread. */
static uintptr_t pte_emutls_number(struct pte_emutls_object *object)
{
    uintptr_t number = __atomic_load_n(&object->number, __ATOMIC_ACQUIRE);

    if (number != 0U)
        return number;
    pte_tiny_lock(&pte_emutls_guard);
    number = object->number;
    if (number == 0U) {
        number = ++pte_emutls_count;
        __atomic_store_n(&object->number, number, __ATOMIC_RELEASE);
    }
    pte_tiny_unlock(&pte_emutls_guard);
    return number;
}

static struct pte_emutls_slots *pte_emutls_grow(struct pte_thread *record,
                                                size_t needed)
{
    struct pte_emutls_slots *slots = record->emutls;
    size_t old_capacity = slots == NULL ? 0U : slots->capacity;
    size_t capacity = needed + 16U;

    slots = realloc(slots, sizeof(*slots) +
                               capacity * sizeof(slots->variables[0]));
    if (slots == NULL)
        abort();
    memset(&slots->variables[old_capacity], 0,
           (capacity - old_capacity) * sizeof(slots->variables[0]));
    slots->capacity = capacity;
    record->emutls = slots;
    return slots;
}

/* The allocation's own address is kept right below the aligned variable. */
static void *pte_emutls_allocate(const struct pte_emutls_object *object)
{
    size_t align = object->align < sizeof(void *) ? sizeof(void *)
                                                  : object->align;
    unsigned char *block = malloc(object->size + align + sizeof(void *));
    uintptr_t aligned;

    if (block == NULL)
        abort();
    aligned = ((uintptr_t)block + sizeof(void *) + align - 1U) &
              ~(uintptr_t)(align - 1U);
    ((void **)aligned)[-1] = block;
    if (object->initial != NULL)
        memcpy((void *)aligned, object->initial, object->size);
    else
        memset((void *)aligned, 0, object->size);
    return (void *)aligned;
}

/* GCC knows both functions as built-ins that take untyped pointers. */
void *PTE_EMUTLS_API(get_address)(void *variable);
void PTE_EMUTLS_API(register_common)(void *variable, size_t size,
                                     size_t align, void *initial);

void *PTE_EMUTLS_API(get_address)(void *variable)
{
    struct pte_emutls_object *object = variable;
    uintptr_t number = pte_emutls_number(object);
    struct pte_thread *record = pte_thread_current_record();
    struct pte_emutls_slots *slots;

    if (record == NULL)
        abort();
    slots = record->emutls;
    if (slots == NULL || slots->capacity < number)
        slots = pte_emutls_grow(record, (size_t)number);
    if (slots->variables[number - 1U] == NULL)
        slots->variables[number - 1U] = pte_emutls_allocate(object);
    return slots->variables[number - 1U];
}

/* Merges tentative definitions of one variable from several objects. */
void PTE_EMUTLS_API(register_common)(void *variable, size_t size,
                                     size_t align, void *initial)
{
    struct pte_emutls_object *object = variable;

    if (object->size < size) {
        object->size = size;
        object->initial = NULL;
    }
    if (object->align < align)
        object->align = align;
    if (initial != NULL && size == object->size)
        object->initial = initial;
}

/* Runs after every TSD destructor, because those may use the variables. */
void pte_emutls_discard(struct pte_thread *record)
{
    struct pte_emutls_slots *slots = record->emutls;
    size_t index;

    record->emutls = NULL;
    if (slots == NULL)
        return;
    for (index = 0; index < slots->capacity; ++index) {
        if (slots->variables[index] != NULL)
            free(((void **)slots->variables[index])[-1]);
    }
    free(slots);
}
