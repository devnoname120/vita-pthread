#include "test.h"

int test_foundation_suite(void);
int test_backend_suite(void);

int main(void)
{
    int result = test_foundation_suite();
    if (result != 0)
        return result;

    return test_backend_suite();
}
