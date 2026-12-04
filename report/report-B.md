## 4.2 B 部分 用户程序装载、首次进入用户态与进程复制

**负责人** 2411294-王烨

Lab5 在 A 已完成的系统调用、陷入返回和用户地址空间复制接口上，进一步打通从内核线程到用户进程的执行链路。本部分首先由 `do_execve()` 和 `load_icode()` 建立新的用户地址空间及执行现场，再通过 `kernel_execve()` 第一次返回用户态；随后补齐普通 `fork()` 的进程层实现，即 `do_fork()` 和 `copy_mm()`。其中，页表及物理页复制直接调用 A 提供的 `dup_mmap()`、`copy_range()`，进程退出和等待回收则由 C 负责的 `do_exit()`、`do_wait()` 等函数完成。
### 4.2.1 `do_execve` 与 `load_icode`
```c
int do_execve(const char *name, size_t len,
              unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size,
                      struct mm_struct **mm_store,
                      struct trapframe *tf);
```
**规格设计**
`do_execve()` 采用“先完整构造新映像，再替换当前进程映像”的两阶段方式。它先将程序名和 ELF 文件内容复制到内核缓冲区，再调用 `load_icode()`。这样，ELF 校验、内存分配和页表建立过程中发生的错误都不会破坏当前进程仍然使用的旧地址空间。
程序名和文件内容的来源由 `len` 及 `current->mm` 区分：`kernel_execve()` 以 `len=0` 调用本函数，直接按内核地址处理参数；用户程序执行 `exec` 时，则通过 `copy_from_user()` 从用户地址空间复制。这里的 `len=0` 仅用于区分调用来源，并不表示 ELF 文件长度为零，真正的文件长度仍由 `size` 给出。用户指针在此之前的合法性检查由 A 实现的系统调用入口配合完成。
`load_icode()` 依次完成以下工作：
1. 检查 ELF 头、程序头表偏移及程序头数量，避免越界读取文件内容。
2. 创建新的 `mm_struct` 和根页表。
3. 遍历 `ELF_PT_LOAD` 段，检查 `p_filesz`、`p_memsz`、段地址及用户地址范围。
4. 按段建立 VMA，按页分配并清零物理页，再复制 `p_filesz` 字节的文件内容。因此，`p_memsz-p_filesz` 对应的部分保持为零，可以正确支持 BSS。
5. 建立用户栈，最后构造用于返回用户态的 `trapframe`。
段内虚拟地址可以不是页对齐的，因此 VMA 保留精确的 `seg_start` 和 `seg_end`，实际页映射则扩展到包含该段的页边界。可读、可写、可执行标志分别转换为相应的 VMA 标志和 PTE 权限，所有用户页均设置 `PTE_U`。程序入口必须位于可执行装载段中，并处于合法的用户地址范围内。
新地址空间和现场全部建立成功后，`do_execve()` 才提交替换：
```c
set_mm_count(newmm, 1);
struct mm_struct *oldmm = current->mm;
current->mm = newmm;
current->pgdir = PADDR(newmm->pgdir);
*current->tf = newtf;
set_proc_name(current, proc_name);
lsatp(current->pgdir);
flush_tlb();
if (oldmm != NULL && mm_count_dec(oldmm) == 0) {
    discard_mm(oldmm);
}
```
提交过程不创建新的 PCB，也不改变 PID，因此 `exec` 的语义是用新程序替换当前进程映像，而不是再创建一个进程。切换页表后才能回收旧地址空间；若旧 `mm` 仍被其他线程共享，则只减少引用计数，不立即销毁。
### 4.2.2 `kernel_execve` 与首次进入用户态
```c
static int kernel_execve(const char *name,
                         unsigned char *binary, size_t size);
```
**规格设计**
只调用 `do_execve()` 并不能启动第一个用户程序。此时执行流仍处于内核线程上下文中，没有一次现成的用户态异常返回可以借用；新现场虽然已经装入 `current->tf`，但 CPU 尚未经过 `RESTORE_ALL` 和 `sret`。因此，`kernel_execve()` 在装载成功后主动进入陷入返回路径：
```c
static int kernel_execve(const char *name,
                         unsigned char *binary, size_t size) {
    int ret = do_execve(name, 0, binary, size);
    if (ret != 0) {
        return ret;
    }
    struct trapframe *tf = current->tf;
    tf->gpr.a0 = 0;
    tf->gpr.a1 = 0;
    forkrets(tf);
    panic("kernel_execve: trap return unexpectedly returned");
}
```
其执行链为：
```text
kernel_execve
  → do_execve / load_icode：准备新 mm 和 trapframe
  → forkrets(current->tf)
  → __trapret / RESTORE_ALL
  → sret：进入用户程序入口
```
这条路径复用了 A 维护的通用上下文恢复代码。`load_icode()` 构造的用户现场中，以下字段最为关键：
| 字段 | 设置值 | 作用 |
| --- | --- | --- |
| `tf->epc` | `elf->e_entry` | 指定第一次返回用户态后的指令地址 |
| `tf->gpr.sp` | `USTACKTOP` | 指定用户栈顶，用户栈向低地址增长 |
| `tf->status` | 清除 `SSTATUS_SPP`，设置 `SSTATUS_SPIE`，清除 `SSTATUS_SIE` | 使 `sret` 返回 U 态，并由 `SPIE` 决定返回后的中断使能状态 |
| 其余通用寄存器 | 初始化为零 | 形成确定的初始用户现场 |

用户栈位于 `[USTACKTOP-USTACKSIZE, USTACKTOP)`，具有可读、可写权限。仅完成 ELF 装载或仅设置 `epc` 都不足以进入用户态，入口地址、用户栈指针和特权级字段必须同时正确。
为支撑上述启动过程，`alloc_proc()` 在 Lab4 的 PCB 基础上完成状态、PID、页目录及链表字段的初始化；`kernel_thread()` 则利用 `s0`、`s1` 保存线程函数和参数，将 `epc` 设置为 `kernel_thread_entry`，最终通过 `do_fork(CLONE_VM, ...)` 创建内核线程。`init_main()` 创建 `user_main`，后者通过 `KERNEL_EXECVE` 或 `KERNEL_EXECVE2` 选择已经链接进内核镜像的用户程序。随后的父子等待和最终回收由 C 实现的 `do_wait()` 闭合。
### 4.2.3 `do_fork` 与 `copy_mm`
```c
int do_fork(uint32_t clone_flags, uintptr_t stack,
            struct trapframe *tf);
static int copy_mm(uint32_t clone_flags,
                   struct proc_struct *proc);
```
**规格设计**
`do_fork()` 负责组织子进程的完整创建过程，而不只是复制页表。其正常顺序为：
```text
分配并初始化 PCB
  → 建立父子关系、复制进程名
  → 分配内核栈
  → copy_mm：建立或共享地址空间
  → copy_thread：复制执行现场并设置调度入口
  → 分配 PID、加入哈希表和进程树
  → wakeup_proc：使子进程可被调度
```
PID、哈希表和进程树链接在关中断临界区内建立，避免其他执行路径观察到半初始化的子进程。发生错误时，按照与资源创建相反的顺序释放地址空间、内核栈和 PCB。
`copy_mm()` 根据创建类型选择不同路径：
| 创建路径 | 地址空间处理 | 子进程的 `pgdir` |
| --- | --- | --- |
| `current->mm == NULL` | 子进程同样不拥有用户 `mm`，适用于内核线程 | `boot_pgdir_pa` |
| `CLONE_VM` 且父进程拥有 `mm` | 直接共享父进程 `mm`，执行 `mm_count_inc()` | 与父进程相同 |
| 普通 `fork()` | 创建新 `mm` 和页目录，再调用 A 的复制接口 | 新页目录的物理地址 |

普通 `fork()` 的核心调用为：
```c
lock_mm(oldmm);
ret = dup_mmap(mm, oldmm);
unlock_mm(oldmm);
```
`dup_mmap()` 复制 VMA 并进一步调用 `copy_range()` 复制实际页面；B 不重复实现 A 的页级复制逻辑。复制失败时，本层负责释放已经建立的目标映射、根页表和 `mm_struct`。普通 `fork()` 传给复制接口的共享标志为零，父子进程最终拥有独立的物理页；`CLONE_VM` 则只共享地址空间并维护引用计数，两种语义不能混用。
`copy_thread()` 将子进程的 `trapframe` 放到内核栈顶，复制父进程现场，并把子进程返回值对应的 `a0` 清零。同时设置：
```c
proc->context.ra = (uintptr_t)forkret;
proc->context.sp = (uintptr_t)proc->tf;
```
因此，子进程第一次获得 CPU 时，先执行 `forkret()`，再通过 `forkrets()` 恢复自己的 `trapframe`，而不是直接从父进程的 C 函数中继续执行。父进程最终得到子进程 PID，子进程则得到零。普通用户 `fork` 还必须保证恢复后的 `sp` 是合法的用户栈指针，不能把内核栈上的 `trapframe` 地址误作用户栈指针。
### 4.2.4 提示词与协作过程
```text
以 Lab4 的进程控制块、内核线程和调度机制为基础，完成 Lab5 中从内核线程启动
第一个用户程序的链路。实现 kernel_execve、do_execve 和 load_icode：ELF 校验或
内存分配失败时不得破坏旧地址空间；成功后提交新 mm、页表和 trapframe，并通过
forkrets 进入通用陷入返回路径，保证 epc、用户 sp 及 SPP/SPIE 设置正确。
同时实现 do_fork 和 copy_mm。普通 fork 创建独立地址空间并调用已有的
dup_mmap/copy_range，CLONE_VM 只共享 mm 并增加引用计数，内核线程不创建用户
地址空间。子进程应通过 forkret 恢复现场，父进程返回子进程 PID，子进程返回 0。
列出各失败点的回滚顺序，并给出首次 sret、fork 返回及 exec 失败的 GDB 检查方法。
```
联调时，`hello` 用于检查第一个用户程序能否被装入并开始执行；`exit` 用例用于联合检查 `fork`、`yield`、`waitpid` 和退出码传递。对非法 ELF、段越界及内存分配失败，应重点确认 `load_icode()` 返回错误后旧 `mm` 仍然有效。A 负责陷入路径和内存复制接口，C 负责退出与等待，B 则保证交给他们的进程现场、地址空间和父子关系已经正确建立。
### 4.2.5 双 GDB 调试首次进入用户态与 `fork`
沿用整合版本的调试方式：宿主 GDB 跟踪带调试符号的 QEMU 7.0.0，RISC-V GDB 加载 `bin/kernel` 和对应的用户程序符号，并设置 `set remotetimeout unlimited`。A 部分记录的同一份 `exit` 映像已有如下观测：
| 观察位置 | 整合版本已有记录 |
| --- | --- |
| 首次用户映像 | `do_execve()` 为 PID 2 的 `exit` 程序建立新地址空间和执行现场。 |
| 首次 `sret` | 返回前 `sepc=0x800020`、`SPP=0`，初始用户栈顶为 `0x80000000`；单步后进入用户 `_start`。 |
| 用户再次陷入内核 | 用户 `ecall` 位于 `0x800130`，其中一次输出调用的 `a0=30`、`a1=73`，进入内核时 `scause=8`。 |
| 系统调用返回 | 分发后 `tf->epc=0x800134`；返回后 `pc=0x800134`、`a0=0`，用户 `sp=0x7ffffed0`。 |

这些观测说明装载、首次进入 U 态以及后续 U/S 双向切换能够衔接。针对 `fork`，还应在 `copy_mm()` 返回后、`copy_thread()` 完成后及 `forkret()` 处设置断点，分别核对父子页目录和 VMA、子进程 `trapframe` 的 `a0=0`、`context.ra/context.sp`，以及子进程实际恢复后的用户 `pc` 和 `sp`。父进程的系统调用返回值应为正的子进程 PID，子进程应为零。
QEMU 仍通过 TCG 翻译执行 `sret`，其 `trans_sret` 会生成对 `helper_sret` 的调用。因此，调试时既要检查陷入帧中的 `epc`、`sstatus`，也要检查辅助函数执行后的来宾 PC 和特权级。仅看到 ELF 已复制到用户页，并不能证明已经成功进入用户态。
### 4.2.6 与操作系统原理的关系
本部分体现了程序、进程和地址空间之间的区别。`exec` 不创建新进程，而是保留 PCB 和 PID，用新程序替换当前进程的地址空间与执行现场；`fork` 则创建新的 PCB、内核栈和执行实体。普通 `fork` 通过复制地址空间形成进程隔离，`CLONE_VM` 通过共享 `mm` 形成同一进程内的线程语义，两者可以复用同一套创建框架。
第一次进入用户态也不需要从 S 态伪造一次 `ecall`。内核只需构造完整的用户现场，并主动进入通用的异常返回路径，最终由 `sret` 根据 `SPP` 完成特权级切换。这与正常用户程序通过系统调用进入内核、再由 `sret` 返回用户态，在本质上使用的是同一套硬件机制。
本实验中的用户程序是在构建时作为二进制数据对象链接进内核镜像的，启动时随内核镜像一起进入内存；`user_main()` 通过链接符号取得其起始地址和大小，运行时再建立用户页表并复制各段内容。常用操作系统则通常由 `exec` 从文件系统打开程序文件，由装载器建立文件映射，并处理动态链接器、命令行参数和按需调页。实验采用预先链接、直接装载的方式，主要是为了在缺少完整文件系统和动态加载机制的环境中，以确定且简单的方式启动第一个用户程序。