#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

//lab6 function3 2411276 林靖然
// 最大步长小于无符号整数取值范围的一半。只要各进程的步进值与上次
// 最小值相差不超过一个最大步长，计数回绕后仍可用有符号差值判断先后。
#define BIG_STRIDE 0x7FFFFFFFU

static int
proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *proc_a = le2proc((skew_heap_entry_t *)a, lab6_run_pool);
    struct proc_struct *proc_b = le2proc((skew_heap_entry_t *)b, lab6_run_pool);
    int32_t difference = (int32_t)(proc_a->lab6_stride - proc_b->lab6_stride);
    return difference < 0 ? -1 : (difference > 0 ? 1 : 0);
}

static void
stride_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    // 每个时间片为一个时钟节拍，便于更精细地按权重分配 CPU 时间。
    rq->max_time_slice = 1;
    rq->lab6_run_pool = NULL;
    rq->stride_base = 0;
}

static void
stride_waking(struct run_queue *rq, struct proc_struct *proc, struct proc_struct *running)
{
    // 进程长时间睡眠期间，步进值可能已多次回绕，唤醒时从当前基准值开始。
    proc->lab6_stride = rq->stride_base;
}

static uint32_t
stride_step(const struct proc_struct *proc)
{
    uint32_t priority = proc->lab6_priority == 0 ? 1 : proc->lab6_priority;
    uint32_t increment = BIG_STRIDE / priority;
    return increment == 0 ? 1 : increment;
}

static void
stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL);
    // 进程可能在首次获得 CPU 后才设置权重。
    // 当前进程重新入队前，按最新权重重新计算本轮步长。
    if (proc == current)
    {
        proc->lab6_stride = rq->stride_base + stride_step(proc);
    }
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }
    proc->rq = rq;
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool,
                                         &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    rq->proc_num++;
}

static void
stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0);
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool,
                                         &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
stride_pick_next(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL)
    {
        return NULL;
    }
    struct proc_struct *proc = le2proc(rq->lab6_run_pool, lab6_run_pool);
    // 更新堆顶进程的步进值后，schedule() 会立即将它移出斜堆。
    rq->stride_base = proc->lab6_stride;
    proc->lab6_stride += stride_step(proc);
    return proc;
}

static void
stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}

struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .waking = stride_waking,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
