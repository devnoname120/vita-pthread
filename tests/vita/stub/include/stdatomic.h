#ifndef PTE_VITA_STUB_STDATOMIC_H
#define PTE_VITA_STUB_STDATOMIC_H

#include <stdint.h>

typedef enum memory_order {
    memory_order_relaxed = __ATOMIC_RELAXED,
    memory_order_consume = __ATOMIC_CONSUME,
    memory_order_acquire = __ATOMIC_ACQUIRE,
    memory_order_release = __ATOMIC_RELEASE,
    memory_order_acq_rel = __ATOMIC_ACQ_REL,
    memory_order_seq_cst = __ATOMIC_SEQ_CST
} memory_order;

typedef _Atomic int atomic_int;
typedef _Atomic unsigned int atomic_uint;
typedef _Atomic uint64_t atomic_uint_fast64_t;

#define atomic_init(object, desired) \
    __c11_atomic_init((object), (desired))
#define atomic_load_explicit(object, order) \
    __c11_atomic_load((object), (order))
#define atomic_store_explicit(object, desired, order) \
    __c11_atomic_store((object), (desired), (order))
#define atomic_fetch_add_explicit(object, operand, order) \
    __c11_atomic_fetch_add((object), (operand), (order))
#define atomic_fetch_sub_explicit(object, operand, order) \
    __c11_atomic_fetch_sub((object), (operand), (order))
#define atomic_exchange_explicit(object, desired, order) \
    __c11_atomic_exchange((object), (desired), (order))
#define atomic_compare_exchange_strong_explicit( \
    object, expected, desired, success, failure) \
    __c11_atomic_compare_exchange_strong( \
        (object), (expected), (desired), (success), (failure))
#define atomic_compare_exchange_weak_explicit( \
    object, expected, desired, success, failure) \
    __c11_atomic_compare_exchange_weak( \
        (object), (expected), (desired), (success), (failure))
#define atomic_signal_fence(order) __c11_atomic_signal_fence((order))

#endif
