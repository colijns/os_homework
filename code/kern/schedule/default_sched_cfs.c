#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

// Lab6 扩展练习二 2411276 林靖然
// 单核调度下用定点数表示虚拟运行时间。
#define CFS_UNIT (1ULL << 32)

static void
cfs_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
    rq->lab6_run_pool = NULL;
    rq->cfs_min_vruntime = 0;
}

static void
cfs_waking(struct run_queue *rq, struct proc_struct *proc, struct proc_struct *running)
{
    // 唤醒时将落后的虚拟运行时间补到队列基准值，保留超出基准的部分。
    if (proc->cfs_vruntime < rq->cfs_min_vruntime)
    {
        proc->cfs_vruntime = rq->cfs_min_vruntime;
    }
    if (running != NULL && running->cfs_vruntime > proc->cfs_vruntime &&
        running->cfs_vruntime - proc->cfs_vruntime >= CFS_UNIT)
    {
        running->need_resched = 1;
    }
}

static void
cfs_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    // 插到虚拟运行时间相同的进程之后，使它们按入队顺序轮转。
    list_entry_t *pos = list_next(&rq->run_list);
    while (pos != &rq->run_list)
    {
        struct proc_struct *queued = le2proc(pos, run_link);
        if (queued->cfs_vruntime > proc->cfs_vruntime)
        {
            break;
        }
        pos = list_next(pos);
    }
    list_add_before(pos, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

static void
cfs_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0 && !list_empty(&proc->run_link));
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
cfs_first(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
    {
        return NULL;
    }
    return le2proc(list_next(&rq->run_list), run_link);
}

static struct proc_struct *
cfs_pick_next(struct run_queue *rq)
{
    struct proc_struct *next = cfs_first(rq);
    if (next != NULL)
    {
        rq->cfs_min_vruntime = next->cfs_vruntime;
        next->time_slice = rq->max_time_slice;
    }
    return next;
}

static void
cfs_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    uint32_t weight = proc->lab6_priority == 0 ? 1 : proc->lab6_priority;
    proc->cfs_vruntime += CFS_UNIT / weight;

    // 运行中的进程不在 run_list 中，求最小虚拟运行时间时也要计入它。
    struct proc_struct *first = cfs_first(rq);
    rq->cfs_min_vruntime = proc->cfs_vruntime;
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    if (first == NULL)
    {
        return;
    }
    if (first->cfs_vruntime <= proc->cfs_vruntime)
    {
        rq->cfs_min_vruntime = first->cfs_vruntime;
        proc->need_resched = 1;
    }
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}

struct sched_class cfs_sched_class = {
    .name = "CFS_scheduler",
    .init = cfs_init,
    .waking = cfs_waking,
    .enqueue = cfs_enqueue,
    .dequeue = cfs_dequeue,
    .pick_next = cfs_pick_next,
    .proc_tick = cfs_proc_tick,
};
