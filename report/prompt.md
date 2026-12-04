# 功能模块二：创建加载第一个用户进程功能

**负责人：** 2411294-王烨
[PROMPT] 在 kern/process/proc.c 完成 do_execve、load_icode、kernel_execve、do_fork、copy_mm，并完善 copy_thread 中用户进程首次运行的现场构造。仅完成本人负责的用户程序装载、首次进入用户态与进程复制，不修改 A 已交付的 dup_mmap、copy_range 及通用陷入返回代码，不实现 C 的 do_exit、do_wait 等退出与等待逻辑。

[RELY] 读取 proc.h、vmm.h、elf.h 中 proc_struct、trapframe、mm_struct、vma_struct 以及 ELF 头、程序头的字段约定，以 A 已实现的 dup_mmap/copy_range 和框架提供的 alloc_pages/free_pages/page2kva、mm 与页目录管理接口为协作及分配来源，沿用 alloc_proc、setup_kstack、get_pid、hash_proc、wakeup_proc，并以 forkret、forkrets、__trapret 和 sret 为现场恢复终点。

[GUARANTEE] exec 成功时保持当前进程的 PCB 和 PID 不变，仅替换用户地址空间与执行现场；ELF 校验、段越界或内存分配失败时不得进入用户态，新分配资源应按创建的逆序释放，旧地址空间仍保持有效。首次 sret 后必须满足 pc=e_entry、sp=USTACKTOP、SPP=0，程序入口和用户栈均位于合法的用户地址空间。普通 fork 的父子进程拥有独立地址空间，父进程返回子进程 PID、子进程返回 0；CLONE_VM 只共享 mm 并增加引用计数，内核线程不创建用户地址空间。

[SPECIFICATION] do_execve 按照“构造新映像→提交新映像→回收旧映像”的顺序执行；load_icode 检查 ELF 头、程序头表及各个 PT_LOAD 段，创建 mm、页目录和 VMA，分配并清零用户物理页，复制 p_filesz 字节的内容，使 p_memsz-p_filesz 区域保持为零，建立用户栈，最后设置 tf->epc=elf->e_entry、tf->gpr.sp=USTACKTOP、其余通用寄存器为初值，并清除 SSTATUS_SPP、设置 SSTATUS_SPIE、清除 SSTATUS_SIE。kernel_execve 调用 do_execve(name,0,binary,size)，成功后不得在 S 态直接跳转执行用户程序，而应主动进入 forkrets(current->tf) 对应的陷入返回路径。do_fork 按 alloc_proc→setup_kstack→copy_mm→copy_thread→关中断建立 PID、哈希及进程树关系→wakeup_proc 的顺序推进，失败沿 bad_fork_cleanup_* 反向释放；copy_mm 在普通 fork 时创建新 mm 和页目录，并在 lock_mm 保护下调用 dup_mmap，由其继续调用 copy_range，失败时释放已经建立的新地址空间；copy_thread 将 trapframe 放到内核栈顶，复制父进程现场并令子进程 a0=0，同时设置 context.ra=forkret、context.sp=(uintptr_t)proc->tf。通过 make qemu 验证 alloc_proc() correct! 后无新增 panic 或 assert 失败，hello 能完成装载、首次进入 U 态并输出 hello pass.；A、C 模块联调完成后，fork、exit 等用例还应满足父子进程返回值正确，并能继续进入退出与等待回收流程。

# 功能模块四：进程退出、主动让出与等待回收功能

**负责人：** 2411276-林靖然
[PROMPT] 在 kern/process/proc.c 完成 do_exit、do_yield、do_kill，以及从模块二划归本模块的 do_wait。仅完成本人负责的进程退出、主动让出、终止指定进程与子进程回收，不修改 A 已交付的 syscall 分发、trapentry.S 陷入返回、dup_mmap、copy_range，也不修改 B 已交付的 do_execve、load_icode、kernel_execve、do_fork、copy_mm；需要时只调用 A 的 user_buffer_check/copy_to_user 和框架提供的 find_proc、wakeup_proc、schedule、unhash_proc、remove_links、put_kstack、kfree 等接口。

[RELY] 读取 proc.h 中 proc_struct 的 state、flags、wait_state、exit_code、kstack、cptr/optr/yptr 字段以及 PROC_RUNNABLE、PROC_SLEEPING、PROC_ZOMBIE、PF_EXITING、WT_CHILD、WT_INTERRUPTED 状态位约定，以 A 已实现的用户缓冲区检查和系统调用入口为退出码回写与参数校验来源，沿用 B 建立的用户进程创建、fork 和首次陷入返回路径，并以 schedule、proc_run 以及 trap 返回用户态前的调度检查为退出与让出的执行终点。

[GUARANTEE] do_exit 不得让 idleproc 和 initproc 退出；必须在进入 PROC_ZOMBIE 之前释放用户地址空间，僵尸态只保留 PCB 和内核栈；退出时唤醒在 WT_CHILD 上睡眠的父进程，并把仍在世的子进程过继给 initproc，确保孤儿进程最终由 init 回收。do_yield 只置 current->need_resched，不直接在系统调用内切换。do_kill 只置 PF_EXITING，不替目标释放资源；拒绝 initproc、僵尸进程和非法 PID，重复 kill 返回 -E_KILLED。do_wait 找到僵尸子进程后先写回退出码，再摘链并释放内核栈和 PCB；从检查子进程到进入睡眠必须保持关中断，不得丢失唤醒；等待中的进程被 kill 后必须能转入 do_exit。

[SPECIFICATION] do_exit 按“切换到内核页表→释放用户地址空间→记录 exit_code 并置 PROC_ZOMBIE→唤醒 WT_CHILD 父进程→把子进程过继给 initproc 并唤醒 init→schedule”的顺序执行，mm 引用计数归零时才调用 discard_mm，idleproc 或 initproc 调用时 panic；do_yield 仅设置 need_resched，实际切换由 trap() 返回用户态前统一调用 schedule()；do_kill 在关中断区间内 find_proc，拒绝 initproc 和 PROC_ZOMBIE，置 PF_EXITING，对 wait_state 含 WT_INTERRUPTED 的睡眠进程调用 wakeup_proc，成功返回 0、重复返回 -E_KILLED、非法返回 -E_INVAL；do_wait 在关中断循环中先检查 current->flags 的 PF_EXITING 并转 do_exit(-E_KILLED)，pid=0 时沿 cptr/optr 链寻找任意僵尸子进程，pid!=0 时按 PID 查找并校验 child->parent==current，找到僵尸后用 copy_to_user 写退出码，再依次 unhash_proc、remove_links、put_kstack、kfree 并返回 0，找不到则置 PROC_SLEEPING 和 WT_CHILD 后 schedule 并重新检查。通过 make grade 验证 yield、exit、spin、badarg、forktest 等用例全部通过，退出码传递、kill 后回收、重复 wait 报错和 init 最终回收均符合预期，并汇总完整测试结果。
