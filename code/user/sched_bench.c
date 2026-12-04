#include <stdio.h>
#include <ulib.h>

#ifndef SCHED_BENCH_LOAD
#define SCHED_BENCH_LOAD 1
#endif

struct job
{
    uint32_t iterations;
    uint32_t priority;
};

#if SCHED_BENCH_LOAD == 0
#define LOAD_NAME "equal"
static const struct job jobs[] = {{30000000U, 1}, {30000000U, 1},
                                  {30000000U, 1}, {30000000U, 1}};
#elif SCHED_BENCH_LOAD == 1
#define LOAD_NAME "mixed"
static const struct job jobs[] = {{60000000U, 1}, {5000000U, 1},
                                  {10000000U, 1}, {25000000U, 1}};
#elif SCHED_BENCH_LOAD == 2
#define LOAD_NAME "weighted"
static const struct job jobs[] = {{30000000U, 1}, {30000000U, 2},
                                  {30000000U, 4}, {30000000U, 8}};
#else
#error Invalid SCHED_BENCH_LOAD
#endif

#define JOB_COUNT (sizeof(jobs) / sizeof(jobs[0]))

static void run_job(const struct job *job)
{
    lab6_setpriority(job->priority);
    volatile uint32_t value = 1;
    for (uint32_t i = 0; i < job->iterations; i++)
    {
        value = value * 1664525U + 1013904223U;
    }
}

int main(void)
{
    int pids[JOB_COUNT];
    lab6_setpriority(8);
    for (size_t i = 0; i < JOB_COUNT; i++)
    {
        int pid = fork();
        assert(pid >= 0);
        if (pid == 0)
        {
            run_job(&jobs[i]);
            exit(0);
        }
        pids[i] = pid;
    }

    for (size_t i = 0; i < JOB_COUNT; i++)
    {
        int status;
        assert(waitpid(pids[i], &status) == 0);
        assert(status == 0);
    }

    for (size_t i = 0; i < JOB_COUNT; i++)
    {
        cprintf("SCHED_BENCH job %d %u %u\n", pids[i], jobs[i].iterations, jobs[i].priority);
    }
    cprintf("SCHED_BENCH done %s %u\n", LOAD_NAME, (unsigned int)JOB_COUNT);
    return 0;
}
