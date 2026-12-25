#include <defs.h>
#include <assert.h>
#include <proc.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <default_sched.h>

static void lab6_pass(const char *name)
{
    cprintf("[Test %s] PASS\n", name);
}

void test_lab6_rr_scheduler(void)
{
    extern struct sched_class default_sched_class;
    
    // Verify scheduler structure
    assert(default_sched_class.name != NULL);
    assert(strcmp(default_sched_class.name, "RR_scheduler") == 0);
    assert(default_sched_class.init != NULL);
    assert(default_sched_class.enqueue != NULL);
    assert(default_sched_class.dequeue != NULL);
    assert(default_sched_class.pick_next != NULL);
    assert(default_sched_class.proc_tick != NULL);
    
    // Test basic functionality with a mock run queue
    struct run_queue test_rq;
    memset(&test_rq, 0, sizeof(test_rq));
    default_sched_class.init(&test_rq);
    assert(test_rq.proc_num == 0);
    assert(test_rq.max_time_slice == MAX_TIME_SLICE);
    
    // Test with a mock process
    struct proc_struct mock_proc;
    memset(&mock_proc, 0, sizeof(mock_proc));
    list_init(&(mock_proc.run_link));
    mock_proc.time_slice = 0;
    mock_proc.pid = 100;
    
    default_sched_class.enqueue(&test_rq, &mock_proc);
    assert(test_rq.proc_num == 1);
    assert(mock_proc.time_slice == MAX_TIME_SLICE);
    
    struct proc_struct *p = default_sched_class.pick_next(&test_rq);
    assert(p != NULL && p->pid == 100);
    
    mock_proc.time_slice = 1;
    mock_proc.need_resched = 0;
    default_sched_class.proc_tick(&test_rq, &mock_proc);
    assert(mock_proc.time_slice == 0);
    assert(mock_proc.need_resched == 1);
    
    default_sched_class.dequeue(&test_rq, &mock_proc);
    assert(test_rq.proc_num == 0);
    
    lab6_pass("RR Scheduler");
}

void test_lab6_stride_scheduler(void)
{
    extern struct sched_class stride_sched_class;
    
    // Verify scheduler structure
    assert(stride_sched_class.name != NULL);
    assert(strcmp(stride_sched_class.name, "stride_scheduler") == 0);
    assert(stride_sched_class.init != NULL);
    assert(stride_sched_class.enqueue != NULL);
    assert(stride_sched_class.dequeue != NULL);
    assert(stride_sched_class.pick_next != NULL);
    assert(stride_sched_class.proc_tick != NULL);
    
    // Test basic functionality with a mock run queue
    struct run_queue test_rq;
    memset(&test_rq, 0, sizeof(test_rq));
    stride_sched_class.init(&test_rq);
    assert(test_rq.proc_num == 0);
    assert(test_rq.lab6_run_pool == NULL);
    
    // Test with mock processes
    struct proc_struct mock_proc1, mock_proc2;
    
    memset(&mock_proc1, 0, sizeof(mock_proc1));
    skew_heap_init(&(mock_proc1.lab6_run_pool));
    mock_proc1.pid = 101;
    mock_proc1.lab6_priority = 1;
    mock_proc1.lab6_stride = 0;
    
    memset(&mock_proc2, 0, sizeof(mock_proc2));
    skew_heap_init(&(mock_proc2.lab6_run_pool));
    mock_proc2.pid = 102;
    mock_proc2.lab6_priority = 2;
    mock_proc2.lab6_stride = 100;
    
    stride_sched_class.enqueue(&test_rq, &mock_proc1);
    assert(test_rq.proc_num == 1);
    assert(test_rq.lab6_run_pool != NULL);
    
    stride_sched_class.enqueue(&test_rq, &mock_proc2);
    assert(test_rq.proc_num == 2);
    
    // Test pick_next selects process with smallest stride
    struct proc_struct *p = stride_sched_class.pick_next(&test_rq);
    assert(p != NULL && p->pid == 101);
    assert(mock_proc1.lab6_stride > 0);
    
    // Test proc_tick
    mock_proc1.time_slice = 1;
    mock_proc1.need_resched = 0;
    stride_sched_class.proc_tick(&test_rq, &mock_proc1);
    assert(mock_proc1.time_slice == 0);
    assert(mock_proc1.need_resched == 1);
    
    // Test dequeue
    stride_sched_class.dequeue(&test_rq, &mock_proc1);
    assert(test_rq.proc_num == 1);
    
    stride_sched_class.dequeue(&test_rq, &mock_proc2);
    assert(test_rq.proc_num == 0);
    assert(test_rq.lab6_run_pool == NULL);
    
    lab6_pass("Stride Scheduler");
}

void test_lab6_fifo_scheduler(void)
{
    struct run_queue test_rq;
    struct proc_struct first, second;
    memset(&test_rq, 0, sizeof(test_rq));
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    list_init(&first.run_link);
    list_init(&second.run_link);
    fifo_sched_class.init(&test_rq);
    first.pid = 201;
    second.pid = 202;

    fifo_sched_class.enqueue(&test_rq, &first);
    fifo_sched_class.enqueue(&test_rq, &second);
    assert(test_rq.proc_num == 2);
    assert(fifo_sched_class.pick_next(&test_rq) == &first);

    fifo_sched_class.dequeue(&test_rq, &first);
    assert(fifo_sched_class.pick_next(&test_rq) == &second);
    second.need_resched = 0;
    fifo_sched_class.proc_tick(&test_rq, &second);
    assert(second.need_resched == 0);
    fifo_sched_class.dequeue(&test_rq, &second);
    assert(test_rq.proc_num == 0);
    assert(fifo_sched_class.pick_next(&test_rq) == NULL);
    lab6_pass("FIFO Scheduler");
}

void test_lab6_sjf_scheduler(void)
{
    struct run_queue test_rq;
    struct proc_struct long_job, short_job, tied_job;
    memset(&test_rq, 0, sizeof(test_rq));
    memset(&long_job, 0, sizeof(long_job));
    memset(&short_job, 0, sizeof(short_job));
    memset(&tied_job, 0, sizeof(tied_job));
    list_init(&long_job.run_link);
    list_init(&short_job.run_link);
    list_init(&tied_job.run_link);
    sjf_sched_class.init(&test_rq);

    long_job.pid = 301;
    long_job.sched_estimated_burst = 16;
    short_job.pid = 302;
    short_job.sched_estimated_burst = 4;
    short_job.sched_burst_ticks = 8;
    tied_job.pid = 303;
    tied_job.sched_estimated_burst = 7;

    sjf_sched_class.enqueue(&test_rq, &long_job);
    sjf_sched_class.enqueue(&test_rq, &short_job);
    sjf_sched_class.enqueue(&test_rq, &tied_job);
    assert(short_job.sched_estimated_burst == 5);
    assert(sjf_sched_class.pick_next(&test_rq) == &short_job);
    sjf_sched_class.dequeue(&test_rq, &short_job);
    assert(sjf_sched_class.pick_next(&test_rq) == &tied_job);
    sjf_sched_class.dequeue(&test_rq, &tied_job);
    assert(sjf_sched_class.pick_next(&test_rq) == &long_job);
    sjf_sched_class.dequeue(&test_rq, &long_job);
    long_job.time_slice = MAX_TIME_SLICE;
    for (int i = 0; i < MAX_TIME_SLICE; i++)
    {
        sjf_sched_class.proc_tick(&test_rq, &long_job);
    }
    assert(long_job.sched_burst_ticks == MAX_TIME_SLICE);
    assert(long_job.time_slice == 0);
    assert(long_job.need_resched == 1);
    assert(test_rq.proc_num == 0);
    lab6_pass("SJF Scheduler");
}

void test_lab6_priority_scheduler(void)
{
    struct run_queue test_rq;
    struct proc_struct low, high;
    memset(&test_rq, 0, sizeof(test_rq));
    memset(&low, 0, sizeof(low));
    memset(&high, 0, sizeof(high));
    list_init(&low.run_link);
    list_init(&high.run_link);
    priority_sched_class.init(&test_rq);
    low.lab6_priority = 1;
    high.lab6_priority = 5;

    priority_sched_class.enqueue(&test_rq, &low);
    priority_sched_class.enqueue(&test_rq, &high);
    assert(priority_sched_class.pick_next(&test_rq) == &high);
    priority_sched_class.dequeue(&test_rq, &high);
    assert(priority_sched_class.pick_next(&test_rq) == &low);
    priority_sched_class.dequeue(&test_rq, &low);
    assert(test_rq.proc_num == 0);
    lab6_pass("Priority Scheduler");
}


// Lab6 C 部分 2411276 林靖然
// 使用独立的运行队列和模拟的进程控制块测试调度策略回调。
void test_lab6_stride_edges(void)
{
    struct sched_class *policy = &stride_sched_class;
    struct run_queue rq;
    struct proc_struct before = {0}, after = {0};
    policy->init(&rq);
    assert(policy->pick_next(&rq) == NULL);

    before.lab6_stride = 0xfffffffeU;
    before.lab6_priority = 0;
    before.time_slice = MAX_TIME_SLICE + 1;
    after.lab6_stride = 2;
    after.lab6_priority = 0xffffffffU;
    after.time_slice = 1;
    policy->enqueue(&rq, &after);
    policy->enqueue(&rq, &before);
    assert(before.time_slice == rq.max_time_slice && after.time_slice == 1);
    assert(policy->pick_next(&rq) == &before);
    assert(before.lab6_stride == 0x7ffffffdU);
    policy->dequeue(&rq, &before);
    policy->enqueue(&rq, &before);
    assert(policy->pick_next(&rq) == &after);
    assert(after.lab6_stride == 3);
    policy->dequeue(&rq, &after);
    policy->proc_tick(&rq, &after);
    assert(after.need_resched && after.time_slice == 0);
    policy->dequeue(&rq, &before);
    assert(rq.proc_num == 0 && rq.lab6_run_pool == NULL);
    assert(before.rq == NULL && after.rq == NULL);
    policy->waking(&rq, &before, NULL);
    assert(before.lab6_stride == 2);
    lab6_pass("Stride wrap and priority bounds");
}

static void
check_cfs_shares(uint32_t second_weight)
{
    struct sched_class *policy = &cfs_sched_class;
    struct run_queue rq;
    struct proc_struct first = {0}, second = {0};
    list_init(&first.run_link);
    list_init(&second.run_link);
    first.lab6_priority = 1;
    second.lab6_priority = second_weight;
    policy->init(&rq);
    policy->enqueue(&rq, &first);
    policy->enqueue(&rq, &second);

    struct proc_struct *running = NULL;
    int first_ticks = 0;
    for (int tick = 0; tick < 120; tick++)
    {
        if (running == NULL || running->need_resched)
        {
            if (running != NULL)
            {
                running->need_resched = 0;
                policy->enqueue(&rq, running);
            }
            running = policy->pick_next(&rq);
            assert(running != NULL);
            policy->dequeue(&rq, running);
        }
        assert(rq.proc_num == 1);
        if (running == &first)
        {
            first_ticks++;
        }
        policy->proc_tick(&rq, running);
    }
    assert(first_ticks == 120 / (1 + second_weight));
    cprintf("CFS weights 1:%u, CPU ticks %d:%d\n", second_weight,
            first_ticks, 120 - first_ticks);
    policy->dequeue(&rq, policy->pick_next(&rq));
    assert(rq.proc_num == 0 && policy->pick_next(&rq) == NULL);
}

void test_lab6_cfs_scheduler(void)
{
    check_cfs_shares(1);
    check_cfs_shares(2);
    struct sched_class *policy = &cfs_sched_class;
    struct run_queue rq;
    struct proc_struct sleeper = {0}, active = {0};
    list_init(&sleeper.run_link);
    list_init(&active.run_link);
    policy->init(&rq);
    policy->enqueue(&rq, &sleeper);
    policy->enqueue(&rq, &active);
    assert(policy->pick_next(&rq) == &sleeper);
    policy->dequeue(&rq, &sleeper);
    policy->proc_tick(&rq, &sleeper);
    assert(sleeper.cfs_vruntime > 0);

    // 模拟一个进程睡眠离队，另一个进程独占 CPU。
    assert(policy->pick_next(&rq) == &active);
    policy->dequeue(&rq, &active);
    for (int tick = 0; tick < 20; tick++)
    {
        policy->proc_tick(&rq, &active);
    }
    assert(active.cfs_vruntime > sleeper.cfs_vruntime);
    policy->waking(&rq, &sleeper, &active);
    assert(sleeper.cfs_vruntime == active.cfs_vruntime);
    policy->enqueue(&rq, &sleeper);
    policy->proc_tick(&rq, &active);
    assert(active.need_resched);
    policy->enqueue(&rq, &active);
    assert(policy->pick_next(&rq) == &sleeper);
    policy->dequeue(&rq, &sleeper);
    policy->dequeue(&rq, &active);
    assert(rq.proc_num == 0 && list_empty(&rq.run_list));
    lab6_pass("CFS shares and wakeup");
}
