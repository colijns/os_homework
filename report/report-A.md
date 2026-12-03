## 4.1 A 部分　系统调用、陷入返回与用户地址空间复制

**负责人**　2411795-阎科霖

Lab5 先复用 Lab2–4 的物理页分配、页表维护和内核线程机制，再由 `initproc` 创建装载第一个用户 ELF 的线程。本部分补齐系统调用和陷入返回所需的接口，并完成普通 `fork()` 的内存复制。B 的 `load_icode()` 构造首次进入用户态的现场，`copy_mm()` 调用 A 的接口复制地址空间。C 的 `do_exit()` 和 `do_wait()` 负责记录退出码、唤醒等待者和回收进程资源。

### 4.1.1 exception_handler 与 syscall

```c
// kern/trap/trap.c
void exception_handler(struct trapframe *tf);

// kern/syscall/syscall.c
void syscall(void);
```

**规格设计**　用户库将调用号放入 `a0`，将参数放入 `a1` 至 `a5`，再执行 `ecall`。`trap()` 把当前陷入帧暂时登记到 `current->tf`。当异常原因为 `CAUSE_USER_ECALL` 时，`exception_handler()` 将帧内 `epc` 前移 4 字节，然后调用 `syscall()`。`ecall` 是 4 字节指令，前移后的地址用于继续执行下一条用户指令。

```c
void syscall(void)
{
    struct trapframe *tf = current->tf;
    uintptr_t num = tf->gpr.a0;
    if (num >= sizeof(syscalls) / sizeof(syscalls[0]) || syscalls[num] == NULL)
    {
        tf->gpr.a0 = -E_INVAL;
        return;
    }

    uint64_t arg[] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
    tf->gpr.a0 = syscalls[num](arg);
}
```

分发表是按调用号索引的稀疏数组。整合版本同时检查数组边界和空槽，并把错误或服务结果写回同一个 `a0` 槽。以 `putc('I')` 为例，陷入前 `a0=30`、`a1=73`，字符输出成功后，用户程序在 `a0` 中读到 `0`。

`sys_wait()` 写退出码，`sys_exec()` 读程序名和 ELF 缓冲区。这些地址先经 `user_mem_check()` 核对 VMA 范围和权限，再逐页核对 `PTE_V`、`PTE_U` 及对应读写位。VMA 可以覆盖尚未建立映射的页，因而还需检查实际 PTE。`wait()` 可以传入空指针，表示省略退出码回传。 

### 4.1.2 SAVE_ALL 与 RESTORE_ALL

**规格设计**　`SAVE_ALL` 在内核栈建立 `trapframe`，其中包含 32 个通用寄存器槽，以及 `sstatus`、`sepc`、`stval` 和 `scause`。`RESTORE_ALL` 按相同偏移取回现场，根据保存的 `sstatus.SPP` 准备返回模式，最后恢复 `sp`。

| 陷入前状态 | `sscratch` 的初值 | 入口选择的栈 |
| --- | --- | --- |
| U 态 | 当前进程内核栈顶 | 交换 `sp` 和 `sscratch` 后，直接在内核栈保存现场 |
| S 态 | 0 | 交换后 `sp` 暂为 0，从 `sscratch` 取回原内核 `sp` |

```asm
# kern/trap/trapentry.S 中 SAVE_ALL 的入口片段
    csrrw sp, sscratch, sp
    bnez sp, _save_context

_restore_kernel_sp:
    csrr sp, sscratch
_save_context:
    addi sp, sp, -36 * REGBYTES
```

保存阶段用 `csrrw s0, sscratch, x0` 取回陷入前的 `sp`，存入帧的第 2 槽，并将 `sscratch` 清零。返回 U 态时，`RESTORE_ALL` 以帧地址加 `36 * REGBYTES` 得到内核栈顶，写入 `sscratch` 供下一次陷入使用。返回 S 态时写入零。恢复 `sstatus` 前清除 `SIE`，直至 `sret` 依据 `SPIE` 恢复中断使能。最后才载入原 `sp`，这样此前的寄存器恢复都能用内核栈上的帧地址寻址。B 构造的首次用户现场也通过 `forkrets()` 进入这条返回路径。 

### 4.1.3 dup_mmap 与 copy_range

```c
// kern/mm/vmm.c
int dup_mmap(struct mm_struct *to, struct mm_struct *from);

// kern/mm/pmm.c
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share);
```

**规格设计**　`dup_mmap()` 接收已准备根页表的空目标地址空间。`copy_mm()` 在持有源 `mm` 锁时调用它。函数按源 VMA 的起止地址和标志建立对应 VMA，再逐区间处理实际映射。普通 `fork()` 传 `share=0`，子进程得到独立物理页，叶 PTE 保持原有 `U/R/W/X` 权限。源区间的未映射页在目标地址空间保持为空。

```c
insert_vma_struct(to, dst);
int ret = copy_range(to->pgdir, from->pgdir, src->vm_start, src->vm_end, 0);
if (ret != 0)
{
    return ret;
}
```

`copy_range()` 用 `get_pte(from, va, 0)` 查找源映射。缺少下级页表时跳至下一段页表覆盖区间。有有效映射时，普通复制分配新页并复制 `PGSIZE` 字节，使用 `page_insert()` 安装目标映射。显式共享路径复用源物理页，由 `page_insert()` 增加引用计数。

提前登记 VMA 的作用是让出错时已有的目标映射可以按区间回收。安装失败时，`copy_range()` 归还当前尚未挂入页表的目的页，`get_pte()` 回滚本次刚创建的上级表。已成功安装的映射由 `copy_mm()` 经 `exit_mmap()` 释放。`exit_range()` 释放空表前检查同一个上级表中的其他条目，避免将相邻 VMA 仍在使用的页表一并释放。 
### 4.1.5 提示词与协作过程

```text

核对 U 态与 S 态两种栈路径，以及非法调用号和用户地址。
目的页或中间页表分配失败时，分别验证临时页释放和部分地址空间回收。
用教师 exit 用例和双 GDB 对照调用号、scause、sepc、栈和返回值。
```


### 4.1.6 双 GDB 调试系统调用与返回

宿主 GDB 跟踪带调试符号的 QEMU 7.0.0，RISC-V GDB 加载 `bin/kernel` 和 `obj/__user_exit.out`，观察同一次 `putc()`。按助教提示在 RISC-V GDB 执行 `set remotetimeout unlimited`，从而在宿主断点暂停 QEMU 时延长来宾调试器的等待。`show remotetimeout` 确认为 `unlimited`，并用该设置完成了下列跟踪。

| 观察位置 | 整合版本实测值 |
| --- | --- |
| 首次进入 U 态 | `do_execve()` 装载 PID 2 的 `exit`。首次 `sret` 取 `sepc=0x800020`、`SPP=0`，初始用户栈顶为 `0x80000000`，单步到 `_start`。 |
| 用户 `ecall` 与内核分发 | `ecall` 位于 `0x800130`，`a0=30`、`a1=73`。进入内核时 `scause=8`，分发时 `tf->epc=0x800134`。 |
| 陷入时的栈 | 内核 `sp=0xffffffffc04a7ec0`，帧中保存的用户 `sp=0x7ffffed0`，处理期间 `sscratch=0`。 |
| 执行 `sret` 前后 | 返回前 `sscratch=0xffffffffc04a8000`。单步后 `pc=0x800134`，`a0=0`，`sp=0x7ffffed0`。 |

QEMU 的 `trans_ecall` 经 `generate_exception` 生成异常辅助函数调用。宿主断点命中 `helper_raise_exception` 时，来宾特权级值为 `0`，异常号为 `8`。`riscv_cpu_do_interrupt` 根据委托配置更新来宾的异常寄存器和入口 PC。`trans_sret` 生成对 `helper_sret` 的调用。实际命中该辅助函数时，来宾特权级值为 `1`，`sepc=0x800134`。宿主回溯出现 `code_gen_buffer` 与 `cpu_tb_exec`，对应 TCG 生成代码的运行路径。 

Lab2 的双 GDB 调试也在 TCG 环境中发生。访存指令翻译后，运行时发生的 TLB 未命中会触发页表遍历。Lab5 的观察对象是特权切换指令生成的辅助函数调用，以及运行时对来宾特权级、PC 和异常寄存器的更新。

### 4.1.7 与操作系统原理的关系

`ecall` 提供受控的特权入口。处理器负责记录异常原因、返回地址和原特权级，操作系统选择陷入处理使用的栈并保存通用寄存器。`a0～a5` 的约定落实了系统调用 ABI。VMA 管理合法地址区间，叶 PTE 决定实际映射与访问权限，内核传递用户缓冲区时需同时检查两层状态。

普通 `fork()` 复制地址空间和用户现场，使父子进程可从同一条指令继续执行，并通过不同返回值区分身份。`exit()` 和 `wait()` 分别处理退出状态与最终回收。实验采用直接装载和复制物理页的方式，按需分页、页面置换、写时复制、多核同步、通过文件系统加载程序和动态链接可在此基础上继续讨论。

