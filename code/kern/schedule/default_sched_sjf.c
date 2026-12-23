#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

static uint32_t
sjf_key(const struct proc_struct *proc)
{
    if (proc->sched_burst_hint != 0)
    {
        return proc->sched_burst_hint;
    }
    return proc->sched_estimated_burst == 0 ? (uint32_t)-1
                                             : proc->sched_estimated_burst;
}

static void
sjf_update_estimate(struct proc_struct *proc)
{
    if (proc->sched_burst_hint == 0 && proc->sched_burst_ticks != 0)
    {
        uint32_t observed = proc->sched_burst_ticks;
        if (proc->sched_estimated_burst == 0)
        {
            proc->sched_estimated_burst = observed;
        }
        else
        {
            uint64_t weighted = (uint64_t)proc->sched_estimated_burst * 3 +
                                observed;
            proc->sched_estimated_burst = (uint32_t)(weighted / 4);
        }
        proc->sched_burst_ticks = 0;
    }
}

static void
sjf_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
    rq->lab6_run_pool = NULL;
}

static void
sjf_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    sjf_update_estimate(proc);
    list_entry_t *le = list_next(&rq->run_list);
    while (le != &rq->run_list)
    {
        struct proc_struct *queued = le2proc(le, run_link);
        if (sjf_key(proc) < sjf_key(queued))
        {
            break;
        }
        le = list_next(le);
    }
    proc->rq = rq;
    list_add_before(le, &proc->run_link);
    rq->proc_num++;
}

static void
sjf_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && !list_empty(&proc->run_link));
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    assert(rq->proc_num > 0);
    rq->proc_num--;
}

static struct proc_struct *
sjf_pick_next(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
    {
        return NULL;
    }
    return le2proc(list_next(&rq->run_list), run_link);
}

static void
sjf_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->sched_burst_ticks != (uint32_t)-1)
    {
        proc->sched_burst_ticks++;
    }
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}

struct sched_class sjf_sched_class = {
    .name = "SJF_scheduler",
    .init = sjf_init,
    .enqueue = sjf_enqueue,
    .dequeue = sjf_dequeue,
    .pick_next = sjf_pick_next,
    .proc_tick = sjf_proc_tick,
};
