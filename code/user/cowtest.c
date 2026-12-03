#include <error.h>
#include <stdio.h>
#include <ulib.h>

enum { PAGE_SIZE = 4096, CHILD_STATUS = 37 };

// Each variable exercises a different leaf mapping.
static volatile int parent_value __attribute__((aligned(PAGE_SIZE)));
static volatile int child_value __attribute__((aligned(PAGE_SIZE)));
static volatile int wait_status __attribute__((aligned(PAGE_SIZE)));

int main(void)
{
    parent_value = 17;
    child_value = 23;
    wait_status = -1;

    // Keep a live mapping of the status page while waitpid writes in the parent.
    int observer = fork();
    if (observer == 0)
    {
        for (;;)
        {
            assert(wait_status == -1);
            yield();
        }
    }
    assert(observer > 0);

    int child = fork();
    if (child == 0)
    {
        assert(parent_value == 17 && wait_status == -1);
        child_value = 29;
        assert(child_value == 29);
        exit(CHILD_STATUS);
    }

    assert(child > 0);
    parent_value = 31;
    assert(waitpid(child, (int *)&wait_status) == 0);
    assert(parent_value == 31 && child_value == 23);
    assert(wait_status == CHILD_STATUS);

    yield();
    assert(kill(observer) == 0);
    int observer_status;
    assert(waitpid(observer, &observer_status) == 0 && observer_status == -E_KILLED);
    cprintf("cowtest pass.\n");
    return 0;
}
