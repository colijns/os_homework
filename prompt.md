# 功能模块二：创建加载第一个用户进程功能

**负责人：** 2411294-王烨
[PROMPT] 在 kern/process/proc.c 完成 do_execve、load_icode、kernel_execve、do_fork、copy_mm，并完善 copy_thread 中用户进程首次运行的现场构造。仅完成本人负责的用户程序装载、首次进入用户态与进程复制，不修改 A 已交付的 dup_mmap、copy_range 及通用陷入返回代码，不实现 C 的 do_exit、do_wait 等退出与等待逻辑。

[RELY] 读取 proc.h、vmm.h、elf.h 中 proc_struct、trapframe、mm_struct、vma_struct 以及 ELF 头、程序头的字段约定，以 A 已实现的 dup_mmap/copy_range 和框架提供的 alloc_pages/free_pages/page2kva、mm 与页目录管理接口为协作及分配来源，沿用 alloc_proc、setup_kstack、get_pid、hash_proc、wakeup_proc，并以 forkret、forkrets、__trapret 和 sret 为现场恢复终点。

[GUARANTEE] exec 成功时保持当前进程的 PCB 和 PID 不变，仅替换用户地址空间与执行现场；ELF 校验、段越界或内存分配失败时不得进入用户态，新分配资源应按创建的逆序释放，旧地址空间仍保持有效。首次 sret 后必须满足 pc=e_entry、sp=USTACKTOP、SPP=0，程序入口和用户栈均位于合法的用户地址空间。普通 fork 的父子进程拥有独立地址空间，父进程返回子进程 PID、子进程返回 0；CLONE_VM 只共享 mm 并增加引用计数，内核线程不创建用户地址空间。

[SPECIFICATION] do_execve 按照“构造新映像→提交新映像→回收旧映像”的顺序执行；load_icode 检查 ELF 头、程序头表及各个 PT_LOAD 段，创建 mm、页目录和 VMA，分配并清零用户物理页，复制 p_filesz 字节的内容，使 p_memsz-p_filesz 区域保持为零，建立用户栈，最后设置 tf->epc=elf->e_entry、tf->gpr.sp=USTACKTOP、其余通用寄存器为初值，并清除 SSTATUS_SPP、设置 SSTATUS_SPIE、清除 SSTATUS_SIE。kernel_execve 调用 do_execve(name,0,binary,size)，成功后不得在 S 态直接跳转执行用户程序，而应主动进入 forkrets(current->tf) 对应的陷入返回路径。do_fork 按 alloc_proc→setup_kstack→copy_mm→copy_thread→关中断建立 PID、哈希及进程树关系→wakeup_proc 的顺序推进，失败沿 bad_fork_cleanup_* 反向释放；copy_mm 在普通 fork 时创建新 mm 和页目录，并在 lock_mm 保护下调用 dup_mmap，由其继续调用 copy_range，失败时释放已经建立的新地址空间；copy_thread 将 trapframe 放到内核栈顶，复制父进程现场并令子进程 a0=0，同时设置 context.ra=forkret、context.sp=(uintptr_t)proc->tf。通过 make qemu 验证 alloc_proc() correct! 后无新增 panic 或 assert 失败，hello 能完成装载、首次进入 U 态并输出 hello pass.；A、C 模块联调完成后，fork、exit 等用例还应满足父子进程返回值正确，并能继续进入退出与等待回收流程。
