#include "test.h"

int test_foundation_suite(void);
int test_backend_suite(void);
int test_cancel_suite(void);
int test_mutex_suite(void);
int test_registry_suite(void);
int test_thread_suite(void);
int test_time_suite(void);

int main(void)
{
    int result = test_foundation_suite();
    if (result != 0)
        return result;

    result = test_backend_suite();
    if (result != 0)
        return result;

    result = test_registry_suite();
    if (result != 0)
        return result;

    result = test_thread_suite();
    if (result != 0)
        return result;

    result = test_cancel_suite();
    if (result != 0)
        return result;

    result = test_mutex_suite();
    if (result != 0)
        return result;

    return test_time_suite();
}
