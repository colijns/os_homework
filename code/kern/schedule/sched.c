#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>

void wakeup_proc(struct proc_struct *proc)
{
    assert(proc->state != PROC_ZOMBIE);
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        if (proc->state != PROC_RUNNABLE)
        {
            proc->state = PROC_RUNNABLE;
            proc->wait_state = 0;
        }
        else
        {
            warn("wakeup runnable process.\n");
        }
    }
    local_intr_restore(intr_flag);
}

//lab4 请补充你在lab4中的代码
//LAB4 function3 2411276-林靖然
/*
 * 处理一次调度请求。从当前线程之后开始扫描，找一个可运行的线程。
 * 扫描链表并交给 proc_run() 期间，保持当前核的中断关闭。
 */
void schedule(void) {
    bool intr_flag;
    list_entry_t *le, *last;
    struct proc_struct *next = NULL;
    local_intr_save(intr_flag);
    {
        current->need_resched = 0; // 本次调度请求已开始处理。
        // idleproc 由专用指针管理，从 proc_list 的头节点开始扫描。
        // 其他线程从自己所在的节点出发，先看它的后继。
        last = (current == idleproc) ? &proc_list : &(current->list_link);
        le = last;
        do {
            // 跳过链表的头节点，它不属于任何 PCB。
            if ((le = list_next(le)) != &proc_list) {
                next = le2proc(le, list_link);
                if (next->state == PROC_RUNNABLE) {
                    break;
                }
            }
        } while (le != last);
        // 扫完一圈都没有可运行线程时，回到 idleproc。
        if (next == NULL || next->state != PROC_RUNNABLE) {
            next = idleproc;
        }
        next->runs ++; // 记录被调度选中的次数。
        if (next != current) {
            proc_run(next);
        }
    }
    local_intr_restore(intr_flag);
}
