## 4.3 C 部分　进程退出、主动让出与等待回收

**负责人** 2411276-林靖然

Lab5 的前两部分由 A 补齐系统调用入口、陷入返回和用户地址空间复制接口，由 B 完成首个用户程序的装载、第一次进入用户态以及 `fork` 的进程层实现。本部分补上用户进程生命周期的最后一段：`do_exit()` 负责结束当前进程并释放资源，`do_yield()` 把当前进程标记为需要重新调度，`do_kill()` 向目标进程投递退出意图，`do_wait()` 由父进程回收已经退出的子进程并取出退出码。四个函数共用 `proc_struct` 的运行状态、等待状态和父子/兄弟链表。

### 4.3.1 do_exit：释放地址空间并转入僵尸态

```c
// kern/process/proc.c
int do_exit(int error_code);
```

**规格设计**　`do_exit()` 不允许 `idleproc` 和 `initproc` 退出。进入函数后先处理当前进程的用户地址空间：此时 CPU 仍可能运行在即将被释放的页表上，因此先把 `proc->pgdir` 切回 `boot_pgdir_pa` 并刷新 TLB，再让 `mm` 的引用计数减一；计数归零时调用 `discard_mm()`，依次执行 `exit_mmap()`、`put_pgdir()` 和 `mm_destroy()`。如果 `mm` 仍被 `CLONE_VM` 创建的线程共享，只减少计数，不立即销毁。

地址空间处理完之后才记录退出码并进入僵尸态：

```c
struct mm_struct *mm = proc->mm;
if (mm != NULL)
{
    // 先切换到内核页表，再释放用户页表。
    proc->mm = NULL;
    proc->pgdir = boot_pgdir_pa;
    lsatp(proc->pgdir);
    flush_tlb();
    if (mm_count_dec(mm) == 0)
    {
        discard_mm(mm);
    }
}

proc->exit_code = error_code;
proc->state = PROC_ZOMBIE;
```

随后唤醒正在 `WT_CHILD` 上睡眠的父进程，并把当前进程的所有子进程迁移到 `initproc` 名下。迁移时沿 `cptr/optr/yptr` 维护兄弟链表；如果迁移过来的子进程已经是僵尸，且 `initproc` 正在等待，就同时唤醒 `initproc`：

```c
while (proc->cptr != NULL)
{
    struct proc_struct *child = proc->cptr;
    proc->cptr = child->optr;
    child->parent = initproc;
    // ... 挂到 initproc->cptr，并维护 yptr/optr ...
    if (child->state == PROC_ZOMBIE && initproc->state == PROC_SLEEPING &&
        initproc->wait_state == WT_CHILD)
    {
        wakeup_proc(initproc);
    }
}
```

最后恢复中断并调用 `schedule()`。僵尸进程不再处于 `PROC_RUNNABLE`，调度器不会选中它，因此正常路径下不会从 `schedule()` 返回。资源清理放在进入僵尸态之前，使僵尸态只需要保留 PCB 和内核栈供父进程回收；把子进程过继给 `initproc`，则避免父进程先退出后子进程无人回收。

### 4.3.2 do_yield：标记重新调度

```c
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}
```

**规格设计**　`do_yield()` 只设置当前进程的 `need_resched`，不在系统调用内部直接调用 `schedule()`。真正切换发生在陷入返回路径上：`trap()` 处理完异常或系统调用后，在返回用户态前检查 `current->need_resched`，满足条件才调用 `schedule()`。这样调度点集中在一处，避免在系统调用分发中途切换内核栈，也保证 `current->tf` 等现场信息已经恢复完整。

定时器中断同样只把 `need_resched` 置1，因此 `do_yield()` 和时钟抢占走的是同一条延迟调度路径，区别只在触发源。

### 4.3.3 do_kill：投递退出意图

```c
// kern/process/proc.c
int do_kill(int pid);
```

**规格设计**　`do_kill()` 在关中断区间内按 PID 查找目标进程，拒绝三类对象：不存在的 PID、`initproc` 以及已经是 `PROC_ZOMBIE` 的进程。对合法目标只设置 `PF_EXITING` 标志，不直接释放它的 PCB 或页表：

```c
struct proc_struct *proc = find_proc(pid);
int ret = -E_INVAL;
if (proc != NULL && proc != initproc && proc->state != PROC_ZOMBIE)
{
    if (proc->flags & PF_EXITING)
    {
        ret = -E_KILLED;
    }
    else
    {
        proc->flags |= PF_EXITING;
        if (proc->state == PROC_SLEEPING && (proc->wait_state & WT_INTERRUPTED))
        {
            wakeup_proc(proc);
        }
        ret = 0;
    }
}
```

目标进程可能在另一条执行流上运行，内核不能替它释放正在使用的内核栈和地址空间，因此 `kill` 只负责“通知”。真正的退出发生在两个检查点：一是目标从陷入返回用户态前，`trap()` 发现 `PF_EXITING` 后调用 `do_exit(-E_KILLED)`；二是目标在 `do_wait()` 的等待循环顶部看到 `PF_EXITING`，同样转入 `do_exit()`。对于睡眠中的目标，`WT_CHILD` 本身包含 `WT_INTERRUPTED` 位，`do_kill()` 会把它唤醒，使它回到等待循环并执行退出。

重复 `kill` 同一个进程返回 `-E_KILLED`，保证标志设置是幂等的。

### 4.3.4 do_wait：回收子进程并传递退出码

```c
// kern/process/proc.c
int do_wait(int pid, int *code_store);
```

**规格设计**　系统调用入口 `sys_wait()` 先对用户传入的 `code_store` 做 `user_buffer_check(..., write=1)`，确认地址落在可写的 VMA 和实际可写的 PTE 上，再把内核指针交给 `do_wait()`。真正写回时使用 `copy_to_user()`，它会在 `memcpy()` 前处理写时复制页，保证退出码只写入调用进程自己的物理页。

`do_wait()` 在一个关中断的循环里反复检查：

```c
for (;;)
{
    if (current->flags & PF_EXITING)
    {
        local_intr_restore(intr_flag);
        return do_exit(-E_KILLED);
    }

    struct proc_struct *child;
    if (pid == 0)
    {
        child = current->cptr;
    }
    else
    {
        child = find_proc(pid);
        if (child != NULL && child->parent != current)
        {
            child = NULL;
        }
    }
    // ... 查找僵尸子进程；找到则 copy_to_user 退出码后回收 ...
}
```

`pid == 0` 表示等待任意一个子进程，沿 `optr` 链跳过尚未退出的子进程，寻找第一个 `PROC_ZOMBIE`；`pid != 0` 时按 PID 查找，并额外检查 `child->parent == current`，防止等待不属于自己的进程。找不到符合条件的子进程时，保存 `PROC_SLEEPING` 和 `WT_CHILD` 后调用 `schedule()`，被唤醒后回到循环顶部重新检查。

找到僵尸子进程后，先把退出码写回用户缓冲区，再依次 `unhash_proc()`、`remove_links()`、`put_kstack()` 和 `kfree()`，最后返回 0。`remove_links()` 会把子进程从父进程的 `cptr` 链和兄弟链上摘除；`put_kstack()` 释放它的内核栈；`kfree()` 回收 PCB。子进程的用户地址空间已经在 `do_exit()` 中释放，这里不再调用 `exit_mmap()`。

从检查子进程到进入睡眠的整个过程保持关中断，原因是子进程可能在检查之后、`schedule()` 之前退出并唤醒父进程；如果这段区间开中断，唤醒会丢失，父进程将永久睡眠。`schedule()` 内部会重新开中断并完成切换，返回后循环再次检查状态，因此不会漏掉已经变成僵尸的子进程。

### 4.3.5 提示词与协作过程

提示词见`prompt.md`。

AI 协助过程中也遇到了一些问题：为了成功完成测试，模型提出对分工之外的函数进行修改，包括 `exception_handler()`、`syscall()`、`init_main()` 和 `interrupt_handler()`；人工逐项核对后，确认这些修改分别用于系统调用入口可见性、非法调用返回值、init 等待回收和用户态时钟抢占，属于必要修复并予以保留。这里有的属于对lab2-4的函数进行必要的补充，有的是对于和AB部分分工对接的问题。还有就是divzero的测试由于GCC版本的问题，始终无法通过，AI发现 `divzero` 在 GCC 13.2 下被优化为直接得到 0，通过反汇编确认没有生成 `divw`，最终我决定使用指导书要求的 GCC 10.2，顺利通过全部测试。

### 4.3.6 测试与实测结果

测试环境为 WSL Ubuntu 24.04，RISC-V 工具链 `riscv64-unknown-elf-gcc 10.2.0`，QEMU `4.1.1`。在 `code` 目录执行 `make grade`，注入 lab5 测试后依次运行 13 个用户用例，全部通过：

| 用例 | 检查内容 | 结果 |
| --- | --- | --- |
| badsegment | 非法段访问触发异常并退出 | OK |
| divzero | 除零异常退出 | OK |
| softint | 用户态软中断处理 | OK |
| faultread | 非法读触发缺页异常 | OK |
| faultreadkernel | 用户态访问内核地址被拒绝 | OK |
| hello | 首个用户程序装载并输出 | OK |
| testbss | BSS 段清零与越界写 | OK |
| pgdir | 用户页表打印 | OK |
| yield | `do_yield()` 多次让出后继续运行 | OK |
| badarg | `fork` 与非法参数处理 | OK |
| exit | `fork`、`do_exit`、`do_wait` 与退出码传递 | OK |
| spin | `do_kill` 终止自旋子进程并由父进程回收 | OK |
| forktest | 大量 `fork` 与逐个 `wait` 回收 | OK |

`make grade` 的汇总结果为 `Total Score: 130/130`。

### 4.3.7 与操作系统原理的关系

进程退出不是简单地释放内存，而是一次受控的状态迁移。`do_exit()` 先释放用户地址空间，再进入 `PROC_ZOMBIE`，把“资源已经归还”和“PCB 仍待父进程回收”分开；僵尸态的存在使父进程能够读取退出码，`do_wait()` 则在读取之后完成最后的 PCB 和内核栈回收。孤儿进程过继给 `initproc`，对应操作系统中的 reaper 机制：没有存活的父进程时，由一个固定的祖先进程兜底回收。

`do_kill()` 只设置 `PF_EXITING`，把真正的退出推迟到目标进程下一次经过陷入返回或等待循环时执行，这体现了“不能从外部释放另一个执行流正在使用的内核栈和地址空间”的约束。实际系统中的信号机制也是异步投递、由目标在安全点处理，思路相同。

等待与唤醒部分体现了等待队列和丢失唤醒问题。父进程把 `wait_state` 置为 `WT_CHILD` 后睡眠，子进程退出时按这个状态唤醒父进程；从检查子进程到调用 `schedule()` 必须保持关中断，否则检查结果会在睡眠前失效。这与原理课中“条件检查与睡眠必须构成原子操作”的结论一致。
