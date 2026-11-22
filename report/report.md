# 操作系统实验报告

## 实验基本信息

| 项目 | 内容 |
| --- | --- |
| 实验名称 | Lab 4：进程管理 |
| 小组成员 | 2411795-阎科霖、2411294-王烨、2411276-林靖然 |
| 完成日期 | 2026-11-22 |

### 小组分工

| 成员 | 负责的模块 |
| --- | --- |
| 2411795-阎科霖 | 功能模块一：虚拟内存页操作功能 |
| 2411294-王烨 | 功能模块二：进程创建及初始化功能 |
| 2411276-林靖然 | 功能模块三：进程调度及扩展练习 |


---

## 一、实验目的

1. 了解虚拟内存管理的基本结构，掌握虚拟内存的组织与管理方式。
2. 了解内核线程创建与执行的管理过程。
3. 了解内核线程的切换和基本调度过程。

---

## 二、实验环境

### 2.1 使用的 AI 工具

| 成员 | AI 编程工具 | 底层模型 |
| --- | --- | --- |
| 2411276-林靖然 | Codex | GPT-6 |
| 2411294-王烨 | ChatGLM | GLM-5.3 |
| 2411795-阎科霖 | Codex | GPT-6 |

### 2.2 编译与运行环境

| 项目 | 环境 |
| --- | --- |
| 操作系统 | WSL2 Ubuntu 24.04 LTS |
| 目标架构 | riscv64 |
| 编译工具 | RISC-V 交叉编译工具链 |
| 虚拟机 | QEMU 4.1.1 |
| 调试工具 | GNU GDB 15.1；riscv64-unknown-elf-gdb 15.1 |

---

## 三、实验整体逻辑分析

### 3.1 从单一执行流到多线程内核

Lab2 解决了物理内存的发现、页分配和启动页表，Lab3 解决了 Trap 现场保存、恢复与时钟中断。到 Lab4 时，内核已经能被中断打断并继续执行，但系统中仍然只有一个执行流。Lab4 要补上两件事：

1. 地址空间描述：用 `mm_struct` 和 `vma_struct` 记录一段虚拟地址空间的布局，并用 `page_insert()` / `page_remove()` 维护页表中的映射。本实验采用预映射方式，建立地址空间时一次性完成映射，不做缺页时按需分配。
2. 执行流的对象：用 `proc_struct` 表示线程/进程，先创建 `idleproc` 和 `initproc`，再通过调度器和上下文切换让它们轮流使用 CPU。

ucore 把线程和进程统一用 `proc_struct` 管理。本实验里的线程都是内核线程：只在内核态运行，共享同一个内核地址空间，因此 `current->mm` 为 `NULL`，`pgdir` 都指向启动页表。用户进程的独立地址空间、系统调用和缺页处理留到后续实验。

### 3.2 两条主线

```text
虚拟内存主线
  mm_struct / vma_struct          描述地址空间布局
        ↓
  get_pte()                       查找或创建页表项
        ↓
  page_insert() / page_remove()   建立 / 撤销映射，维护引用计数与 TLB

进程管理主线
  alloc_proc()                    分配并初始化 PCB
        ↓
  proc_init()                     把当前执行流包装成 idleproc，创建 initproc
        ↓
  kernel_thread() / do_fork()     构造内核栈、trapframe、context 并登记
        ↓
  schedule() / proc_run()         选择线程、切换 current 与 satp
        ↓
  switch_to()                     保存/恢复被调用者保存寄存器
```

两条主线在 `proc_struct` 处汇合：`pgdir` 保存页表根物理地址，`kstack` 保存内核栈，`tf` 保存中断帧，`context` 保存切换现场。进程切换时既要换栈和寄存器，也要把新线程的 `pgdir` 写入 `satp`。

### 3.3 实际执行顺序

`kern_init()` 中的调用顺序为：

```text
entry.S：保存 DTB 地址，设置启动页表
          ↓
kern_init()
    ├─ pmm_init()：物理页管理、页表接口、kmalloc_init()
    ├─ pic_init() / idt_init()：中断控制器与 Trap 入口
    ├─ vmm_init()：检查 mm_struct / vma_struct
    ├─ proc_init()：创建 idleproc 与 initproc
    ├─ clock_init() / intr_enable()
    └─ cpu_idle()：idleproc 开始空转
          ↓
       schedule() → proc_run() → switch_to()
          ↓
       forkret → forkrets → __trapret → kernel_thread_entry → init_main
```

`proc_init()` 结束时，`initproc` 只是“已经挂到 `proc_list` 上、状态为 `PROC_RUNNABLE` 的线程”，还没有真正执行。真正让它跑起来的是 `cpu_idle()` 里的第一次 `schedule()`。

---

## 四、实验内容与实现

### 4.1 功能模块一：虚拟内存页操作与 PCB 分配

**负责人：** 2411795-阎科霖。

本模块包含两部分：`kern/mm/pmm.c` 中的 `page_insert()`、`page_remove()` 以及 `get_pte()` 的失败回滚；`kern/process/proc.c` 中的 `alloc_proc()`。前者负责“把物理页挂到线性地址上、再安全地摘下来”，后者负责“从 SLUB 取一块内存并初始化成安全的 PCB”。指导书把 `alloc_proc()` 归在功能模块二，本组按“PCB 是线程创建的前置条件”把它与页表操作一起交给 A，B 从 `proc_init()` 开始接手。

#### 4.1.1 模块职责与依赖

`page_insert()` 和 `page_remove()` 建立在框架已经提供的 `get_pte()` 之上。`get_pte(pgdir, la, create)` 负责沿 Sv39 的页表层级找到 `la` 对应的页表项：

- `PDX1(la)` 索引第一级页目录，`PDX0(la)` 索引第二级页目录，`PTX(la)` 索引最后一级页表；
- 某一级页表不存在且 `create` 为真时，`get_pte()` 用 `alloc_page()` 申请一页、清零、设置引用计数为 1，并把页号写进上一级表项；
- 返回的是该页表项的内核虚拟地址，调用者可以直接读写 `*ptep`。

因此 `page_insert()` / `page_remove()` 不需要重复遍历页表，只需要处理“页表项内容、物理页引用计数、TLB 状态”三者的同步。

#### 4.1.2 page_insert：建立或更新映射

`page_insert()` 的接口为：

```c
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm);
```

实现如下：

```c
int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL)
    {
        return -E_NO_MEM;
    }

    // Pin the new page before replacing an old mapping to the same page.
    page_ref_inc(page);
    if (*ptep & PTE_V)
    {
        if (pte2page(*ptep) == page)
        {
            // Updating permissions must not add a reference or free the page.
            page_ref_dec(page);
        }
        else
        {
            page_remove_pte(pgdir, la, ptep);
        }
    }
    *ptep = pte_create(page2ppn(page), perm);
    tlb_invalidate(pgdir, la);
    return 0;
}
```

处理顺序可以拆成四步：

1. **先拿到页表项。** `get_pte(pgdir, la, 1)` 允许在需要时分配中间页表。返回 `NULL` 说明中间页表分配失败，直接返回 `-E_NO_MEM`，此时还没有修改任何映射。
2. **先给新页加引用。** `page_ref_inc(page)` 在替换旧映射之前执行。原因是旧映射可能正好映射到同一个物理页：如果先撤销旧映射，引用计数可能降到 0 并 `free_page()`，新映射就指向了一个已经被回收的页。先加引用可以保证在旧映射被撤销期间，这个页始终有人“持有”。
3. **处理旧映射。** 如果原来的页表项有效且指向同一个页，说明这次只是改权限，早先的 `page_ref_inc()` 用 `page_ref_dec()` 抵消，引用计数保持不变；如果指向不同的页，调用 `page_remove_pte()` 清掉旧项、失效 TLB、递减旧页引用计数，旧页引用为 0 时释放。
4. **写入新项并失效 TLB。** `pte_create(page2ppn(page), perm)` 会自动带上 `PTE_V`，把物理页号和权限位写入页表项；最后 `tlb_invalidate(pgdir, la)` 让这个线性地址的旧翻译失效，避免 CPU 继续使用旧 TLB 项。

边界情况：

- `la` 原来没有映射：`*ptep` 无效，直接写新项；
- `la` 原来映射同一页：只改权限，不改变引用计数；
- `la` 原来映射其他页：旧页引用计数减一，必要时释放；
- 中间页表分配失败：`get_pte()` 已经回滚本次新建的表，`page_insert()` 返回 `-E_NO_MEM`，不留下半完成映射。

#### 4.1.3 page_remove：幂等撤销映射

`page_remove()` 和内部的 `page_remove_pte()` 为：

```c
static void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    {
        struct Page *page = pte2page(*ptep);
        // Stop translating this address before the physical page can be reused.
        *ptep = 0;
        tlb_invalidate(pgdir, la);
        if (page_ref_dec(page) == 0)
        {
            free_page(page);
        }
    }
}

void page_remove(pde_t *pgdir, uintptr_t la)
{
    // A missing mapping is a no-op and must not allocate new page tables.
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep != NULL)
    {
        page_remove_pte(pgdir, la, ptep);
    }
}
```

要点：

- `get_pte(pgdir, la, 0)` 的 `create=0` 表示只查不建。如果中间页表本来就不存在，返回 `NULL`，`page_remove()` 直接返回；地址没有映射不是错误。
- `page_remove_pte()` 先把页表项清 0，再失效 TLB，最后递减引用计数。清项必须在释放物理页之前完成，否则 TLB 或页表遍历可能仍然把该地址翻译到即将被复用的页。
- 引用计数减到 0 才 `free_page()`；如果这个页还被其他映射引用（别名映射），只减计数，不释放。
- 对同一地址重复调用 `page_remove()` 是安全的：第二次 `*ptep` 已经无效，函数什么也不做。

#### 4.1.4 get_pte 的失败回滚

`get_pte()` 需要两级中间页表：`PDX1` 对应的第一级页目录和 `PDX0` 对应的第二级页目录。如果第一级页表是本次新建的，而第二级页表分配失败，不能把新建的第一级页表留在页目录里，否则它既没有被任何映射使用，也没有人负责释放，形成泄漏；更糟的是，后续查找会看到一个“有效但内容为空”的中间页表。

A 的实现增加了一个 `new_table` 指针，只记录本次调用新建的第一级页表：

```c
struct Page *new_table = NULL;
pde_t *pdep1 = &pgdir[PDX1(la)];
if (!(*pdep1 & PTE_V))
{
    // ... alloc_page(), set_page_ref(page, 1), memset, *pdep1 = ...
    new_table = page;
}
pde_t *pdep0 = &((pte_t *)KADDR(PDE_ADDR(*pdep1)))[PDX0(la)];
if (!(*pdep0 & PTE_V))
{
    struct Page *page;
    if (!create || (page = alloc_page()) == NULL)
    {
        // LAB4 A 2411795: undo only the table allocated by this lookup.
        if (new_table != NULL)
        {
            *pdep1 = 0;
            set_page_ref(new_table, 0);
            free_page(new_table);
        }
        return NULL;
    }
    // ...
}
```

回滚只针对 `new_table`：如果第一级页表在调用前就已经存在，`new_table` 为 `NULL`，失败时不能清掉它，也不能释放它，因为那张表可能已经被其他地址使用。

#### 4.1.5 alloc_proc：分配并初始化 PCB

`alloc_proc()` 从 `kmalloc()` 取一块 `sizeof(struct proc_struct)` 的内存，然后整体清零并设置安全初值：

```c
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        // Clear the saved context, trapframe pointer, name and resource fields.
        memset(proc, 0, sizeof(struct proc_struct));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        // Kernel threads start with the shared kernel page table (physical PA).
        proc->pgdir = boot_pgdir_pa;
        list_init(&(proc->list_link));
        list_init(&(proc->hash_link));
    }
    return proc;
}
```

字段含义与初值：

| 字段 | 初值 | 理由 |
| --- | --- | --- |
| `state` | `PROC_UNINIT` | 还没登记，不能参与调度 |
| `pid` | `-1` | 尚未分配 PID，`proc_init()` 的检查也依赖这个初值 |
| `pgdir` | `boot_pgdir_pa` | 内核线程共享启动页表；`satp` 需要的是**物理地址** |
| `kstack` | 0 | 等 `setup_kstack()` 分配 |
| `need_resched` | 0 | 新线程还没准备好被调度 |
| `parent` / `mm` / `tf` | `NULL` | 等 `do_fork()` / `copy_thread()` 填写 |
| `context` / `name` / `flags` | 全 0 | 尚未保存现场、尚未命名 |
| `list_link` / `hash_link` | 自环 | `list_init()` 后可以安全地 `list_add()` / `list_del()` |

`kmalloc()` 返回的内存不保证为零，所以必须 `memset()` 整个结构体，而不是只初始化几个字段。`alloc_proc()` 失败时返回 `NULL`，不留下半初始化的 PCB。

---

### 4.2 功能模块二：内核线程的创建与首次运行现场构造
本部分承接功能模块一（A 已完成的 `page_insert()` / `page_remove()` / `alloc_proc()`）所提供 PCB 约定和物理页管理接口，在 `kern/process/proc.c` 中实现进程模块的初始化与内核线程的创建：`proc_init()` 负责把当前执行流包装成 0 号内核线程 idleproc，并通过 `kernel_thread()` 创建执行 `init_main` 的 1 号内核线程 initproc；`do_fork()` 则组合 `setup_kstack`、`copy_mm`、`copy_thread` 完成新线程的资源构造与登记；`copy_thread()` 落成首次恢复所需的 `trapframe` 与 `context`。
#### 4.2.1 idleproc 的建立与 initproc 的注册
**负责人：** 2411294-王烨。
```c
// kern/process/proc.c
void proc_init(void);
```
**规格设计：** 函数无输入输出。执行前先对 `proc_list` 与 `hash_list[HASH_LIST_SIZE]` 完成链表初始化，这是后续 `list_add` / `hash_proc` 能正常工作的前提。随后调用 A 已实现的 `alloc_proc()` 取得一个初值齐全的 PCB，将其升级为 0 号内核线程 idleproc：`pid=0`、`state=PROC_RUNNABLE`、`kstack=(uintptr_t)bootstack`（直接复用内核启动栈，不再单独分配）、`need_resched=1`（保证一进入 `cpu_idle` 就主动让出 CPU）、名字设为 `"idle"`，同时把全局 `current` 指向它，`nr_process++`。idleproc 不参与 `proc_list` 链表，是唯一仅靠 `current` / `idleproc` 指针引用的线程。之后调用 `kernel_thread(init_main, "Hello world!!", 0)` 创建 initproc；若返回 pid ≤ 0 则 `panic("create init_main failed.")`，否则用 `find_proc(pid)` 反查 PCB、把名字设为 `"init"`。函数末尾以两条断言回归检查 `idleproc->pid == 0` 与 `initproc->pid == 1`，覆盖 PID 分配和 hash 查找两条链路。
#### 4.2.2 kernel_thread 与 do_fork：新线程的资源构造与登记
**负责人：** 2411294-王烨。
```c
// kern/process/proc.c
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
```
**规格设计：** `kernel_thread` 输入为函数指针 `fn`、参数 `arg` 与克隆标志 `clone_flags`，返回新线程 PID 或负错误码。函数先在栈上构造一个临时 `trapframe tf` 并清零，再把"线程首次被调度后将跳到哪里、用什么参数"编码进这份现场：`tf.gpr.s0 = fn`、`tf.gpr.s1 = arg`，`tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE`（保证 `sret` 后回到 S 模式、且中断使能状态由 SPIE 决定，避免首次切换时立刻被时钟中断打断），`tf.epc = kernel_thread_entry` 作为首次执行的入口。最后通过 `do_fork(clone_flags | CLONE_VM, 0, &tf)` 完成 fork：`CLONE_VM` 表示与父线程共享地址空间，`stack=0` 让 `copy_thread` 用 `proc->tf` 自身地址作为子线程的初始 sp。
关键代码为：
```c
int
do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf) {
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;
    if (nr_process >= MAX_PROCESS) {
        goto fork_out;
    }
    ret = -E_NO_MEM;
    if ((proc = alloc_proc()) == NULL) {
        goto fork_out;
    }
    proc->parent = current;
    if (setup_kstack(proc) != 0) {
        goto bad_fork_cleanup_proc;
    }
    if (copy_mm(clone_flags, proc) != 0) {
        goto bad_fork_cleanup_kstack;
    }
    copy_thread(proc, stack, tf);
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        list_add(&proc_list, &(proc->list_link));
        nr_process ++;
    }
    local_intr_restore(intr_flag);
    wakeup_proc(proc);
    ret = proc->pid;
fork_out:
    return ret;
bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}
```
清理链的顺序严格与获取顺序相反：`setup_kstack` 失败只需 `kfree(proc)`；`copy_mm` 失败则需先 `put_kstack(proc)` 再 `kfree(proc)`；`copy_thread` 之后不再有失败分支，登记段在关中断下原子完成，因此不会出现"已在 proc_list 上却因后续失败被释放"的悬挂节点。
`copy_mm` 在本实验中作为占位实现保留完整形态：以 `assert(current->mm == NULL)` 限定 lab4 阶段只服务内核线程，`clone_flags & CLONE_VM` 成立时直接共享父进程的 `mm` 并 `mm_count_inc`，否则才走真正的复制路径。
#### 4.2.3 copy_thread：落成"首次恢复"所需的 Trapframe 与 Context
**负责人：** 2411294-王烨。
```c
// kern/process/proc.c
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf);
```
**规格设计：** 输入为已完成 `setup_kstack` 的 PCB、目标栈顶 `esp`（内核线程传 0）、父进程临时 `trapframe tf`。函数把子线程的中断帧固定放在其内核栈顶端：`proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE - sizeof(struct trapframe))`，再通过 `*(proc->tf) = *tf` 把 `kernel_thread` 准备好的现场整体复制过去。随后做两处子线程特有修正：`tf->gpr.a0 = 0` 让子进程首次"返回值"为 0，与 `fork` 语义对应；`tf->gpr.sp` 取 `esp==0 ? (uintptr_t)proc->tf : esp`，即内核线程把中断帧自身地址作为栈顶。最后写两个切换字段：`proc->context.ra = (uintptr_t)forkret`（线程被 `switch_to` 切入后第一条指令入口）与 `proc->context.sp = (uintptr_t)proc->tf`（让 `forkret` 能立即通过 `forkrets(current->tf)` 跳到 `__trapret` 完成首次现场恢复）。
关键代码为：
```c
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf) {
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE
                                    - sizeof(struct trapframe));
    *(proc->tf) = *tf;
    // Set a0 to 0 so a child process knows it's just forked
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}
```

**最终提示词：**
```text
[PROMPT] 在 kern/process/proc.c 完成 proc_init、kernel_thread、do_fork、
copy_mm、copy_thread，学号 2411294 王烨。
仅完成本人负责的进程创建与首次运行现场构造部分，
不修改 A 已交付的 alloc_proc 与 page_insert/page_remove，不实现 C 的
cpu_idle/schedule/proc_run/switch_to。
[RELY] 读取 proc.h 中 proc_struct / context / trapframe 的字段约定，
以 A 已实现的 alloc_proc（pgdir 指向 boot 页表物理地址、其余字段清零）
与 alloc_pages/free_pages/page2kva 接口为唯一分配来源，
以框架的 kernel_thread_entry、forkret、forkrets、__trapret 为切换终点。
[GUARANTEE] proc_init 先 list_init(proc_list) 与 hash_list 再创建线程；
idleproc 复用 bootstack、need_resched=1、current=idleproc、nr_process++；
initproc 通过 kernel_thread 创建，失败时 panic("create init_main failed.")，
成功后 find_proc(pid) 反查并命名 "init"，末尾 assert idleproc->pid==0
且 initproc->pid==1。
[SPECIFICATION] kernel_thread 把 fn/arg 写入 s0/s1，
tf.status=(sstatus|SPP|SPIE)&~SIE，tf.epc=kernel_thread_entry，
经 do_fork(clone_flags|CLONE_VM,0,&tf) 进入 fork 流程；
do_fork 按 alloc_proc→setup_kstack→copy_mm→copy_thread→关中断段
(get_pid+hash_proc+list_add+nr_process++)→wakeup_proc 顺序推进，
失败沿 bad_fork_cleanup_* 反向释放；copy_mm 在 CLONE_VM 时共享 mm 并
mm_count_inc；copy_thread 把 tf 置于 kstack+KSTACKSIZE-sizeof(trapframe)、
a0=0、sp=proc->tf、context.ra=forkret、context.sp=proc->tf。
通过 make qemu 验证 alloc_proc() correct! 之后无 panic、无 assert 失败，
initproc 已就绪挂入 proc_list，等待功能模块三接管调度。
```

---

### 4.3 功能模块三：进程调度与上下文切换

**负责人：** 2411276-林靖然

本部分承接功能模块二构造好的首次运行现场，在 `kern/process/proc.c`、`kern/schedule/sched.c`、`kern/process/switch.S` 中实现 `cpu_idle()`、`schedule()`、`proc_run()`、`switch_to()`，让已经创建出来的内核线程真正被 CPU 执行；同时负责打通 `switch_to → forkret → forkrets → __trapret → kernel_thread_entry` 这条首次执行链路。

#### 4.3.1 整体逻辑线

本节处于整个 lab4 执行链的后半段：

```
kern_init
  → pmm_init          物理内存管理
  → pic_init/idt_init 中断
  → vmm_init          虚拟内存管理
  → proc_init         创建 idleproc 与 initproc
  → clock_init / intr_enable
  → cpu_idle          idleproc 开始空转，发现 need_resched 就调度
      → schedule      选出下一个就绪线程
      → proc_run      切换 current、页表和执行现场
      → switch_to     保存旧上下文、恢复新上下文
```

前面两个模块解决的是“地址空间准备好了没有”和“线程对象造出来了没有”，本模块解决的是“让线程真正跑起来”。本实验的调度点唯一位于 `cpu_idle()` 中，属于协作式调度。

#### 4.3.2 cpu_idle：空闲线程的执行主体

**函数：** `void cpu_idle(void);`（`kern/process/proc.c`）

**设计：** 函数不返回。`proc_init()` 把 `idleproc->need_resched` 置为 1，因此一进入 `cpu_idle()` 就会调用 `schedule()` 让出 CPU；之后每次被调度回来，都重新检查 `need_resched`。没有就绪线程时，`schedule()` 会回退到 `idleproc`，循环继续。

关键代码：

```c
void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}
```

#### 4.3.3 schedule：选择下一个就绪线程

**函数：** `void schedule(void);`（`kern/schedule/sched.c`）

**设计：** 在关中断临界区内完成选择。先把 `current->need_resched` 清零，然后从 `proc_list` 中找下一个处于 `PROC_RUNNABLE` 的线程：当前线程不是 `idleproc` 时，从 `current->list_link` 的下一个节点开始查找，形成轮转调度；当前线程是 `idleproc` 时，从链表头开始查找，保证所有线程机会均等；环形遍历一圈仍未找到，就回退 `idleproc` 保底。选中者 `runs` 加 1；如果选中者不是当前线程，再调用 `proc_run()` 完成切换。

关键代码：

```c
void schedule(void) {
    bool intr_flag;
    list_entry_t *le, *last;
    struct proc_struct *next = NULL;
    local_intr_save(intr_flag);
    {
        current->need_resched = 0;
        // 轮转调度：从当前线程的下一个位置开始查找；当前是 idleproc 时从链表头开始。
        last = (current == idleproc) ? &proc_list : &(current->list_link);
        le = last;
        do {
            if ((le = list_next(le)) != &proc_list) {
                next = le2proc(le, list_link);
                if (next->state == PROC_RUNNABLE) {
                    break;
                }
            }
        } while (le != last);
        // 找不到其他就绪线程时，回退到 idleproc 保底。
        if (next == NULL || next->state != PROC_RUNNABLE) {
            next = idleproc;
        }
        next->runs ++;
        if (next != current) {
            proc_run(next);
        }
    }
    local_intr_restore(intr_flag);
}
```

`do...while (le != last)` 的作用是保证环形遍历完整一圈：从 `last` 出发，走遍所有节点后回到 `last` 才结束，不会漏掉当前线程之前的节点。

#### 4.3.4 proc_run：切换当前线程与地址空间

**函数：** `void proc_run(struct proc_struct *proc);`（`kern/process/proc.c`）

**设计：** 目标与当前线程相同时直接返回；否则在关中断临界区内依次完成：先保存旧线程指针并更新 `current`，再把新线程的页表基址写入 `satp`（Sv39 模式位 | `pgdir >> RISCV_PGSHIFT`），然后执行 `flush_tlb()`，调用 `switch_to(&prev->context, &current->context)`，最后恢复进入前的中断状态。

关键代码：

```c
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current;
        local_intr_save(intr_flag);
        {
            current = proc;
            // pgdir 保存页表的物理地址（satp 写法参照 enable_paging）。
            write_csr(satp, 0x8000000000000000 | (proc->pgdir >> RISCV_PGSHIFT));
            flush_tlb();
            switch_to(&(prev->context), &(current->context));
        }
        local_intr_restore(intr_flag);
    }
}
```

关键点有三个。第一，为什么要关中断：`current`、`satp`、栈三者必须一起切换，被中断打断会出现“current 已是新线程、页表还是旧的”的半切换状态。第二，为什么要写 `satp`：`pgdir` 是页表根节点的物理地址，CPU 通过 `satp` 找到当前页表；`libs/riscv.h` 里的 `lsatp()` 是 Sv32 遗留写法，无法表达 Sv39，因此参照 `enable_paging()` 的写法。第三，为什么要刷 TLB：页表根变了，旧的地址翻译缓存必须失效。

#### 4.3.5 switch_to：最底层的上下文切换

**函数：** `void switch_to(struct context *from, struct context *to);`（`kern/process/switch.S`）

**设计：** 只保存和恢复被调用者保存寄存器，寄存器布局严格对应 `struct context`：

```
偏移  0: ra      8: sp     16: s0   24: s1   32: s2   40: s3
      48: s4    56: s5     64: s6   72: s7   80: s8   88: s9
      96: s10  104: s11
```

关键代码：

```asm
.globl switch_to
switch_to:
    sd ra,   0(a0)
    sd sp,   8(a0)
    sd s0,  16(a0)
    ...
    sd s11, 104(a0)

    ld ra,   0(a1)
    ld sp,   8(a1)
    ld s0,  16(a1)
    ...
    ld s11, 104(a1)

    ret
```

为什么只保存 14 个寄存器：线程切换发生在函数调用内部，编译器会负责保存调用者保存寄存器，我们只需要保存被调用者保存寄存器。`a0/a1` 是参数寄存器，不参与保存。`ret` 返回到 `to->ra`，对于新线程就是 `forkret`。

#### 4.3.6 最终提示词

完整提示词见 `report/prompt.md` 中“功能模块三”。

### 4.4 中断开关思考题

**题目：** 说明语句 `local_intr_save(intr_flag); ... local_intr_restore(intr_flag);` 是如何实现开关中断的。

实现位于 `kern/sync/sync.h`：

```c
static inline bool __intr_save(void) {
    if (read_csr(sstatus) & SSTATUS_SIE) {
        intr_disable();
        return 1;
    }
    return 0;
}

static inline void __intr_restore(bool flag) {
    if (flag) {
        intr_enable();
    }
}

#define local_intr_save(x)    do { x = __intr_save(); } while (0)
#define local_intr_restore(x) __intr_restore(x);
```

`intr_disable()` 通过 `clear_csr(sstatus, SSTATUS_SIE)` 清除 S 模式全局中断使能位，`intr_enable()` 通过 `set_csr` 置位。

关键设计是保存旧状态：`__intr_save()` 在关中断前先读 `SSTATUS_SIE`，把“原来是否开启”存入 `intr_flag`；`__intr_restore()` 只在原来开启时才重新开中断。这样支持嵌套：外层已经关中断时，内层 save 返回 0，内层 restore 什么也不做，不会提前打开外层的临界区。

`proc_run()` 和 `schedule()` 都使用这一机制，保证“修改 current、切换 satp、切换栈”以及“遍历并修改进程链表”这些操作在单核上原子完成。

### 4.5 分页模式思考题

**题目：** 结合 Sv32、Sv39、Sv48 的异同，解释 `get_pte()` 中两段相似的代码为什么如此相像；并讨论把页表项查找和页表页分配合并在一个函数里是否合适。

#### 4.5.1 三种分页模式的异同

| 模式 | 虚拟地址位数 | 页表级数 | 地址切分 | 页表项大小 | 单级页表项数 | 可寻址空间 |
|---|---|---|---|---|---|---|
| Sv32 | 32 | 2 | 10 + 10 + 12 | 4 字节 | 1024 | 4 GB |
| Sv39 | 39 | 3 | 9 + 9 + 9 + 12 | 8 字节 | 512 | 512 GB |
| Sv48 | 48 | 4 | 9 + 9 + 9 + 9 + 12 | 8 字节 | 512 | 256 TB |

共同点：地址都按“页内偏移 + 若干级虚拟页号”切分；每一级都用一段虚拟页号作为索引，去一张页表里取出下一级页表的物理地址；最后一级页表项存目标物理页号和权限位；三种模式都支持大页（Sv32 的 4 MB megapage，Sv39/Sv48 的 2 MB、1 GB 大页）。

差异点：Sv32 用 10 位索引、4 字节页表项，Sv39/Sv48 用 9 位索引、8 字节页表项，因为物理页号字段更宽；Sv32 两级、Sv39 三级、Sv48 四级；可寻址的虚拟地址空间大小也随位数不同。

#### 4.5.2 两段代码为什么相像

`get_pte()` 的第一段处理 `PDX1(la)`，完成“根页表 → 二级页表”；第二段处理 `PDX0(la)`，完成“二级页表 → 三级页表”。两段做的是同一件事：用当前级的索引取出页表项；页表项无效且 `create` 为真时，分配一页、清零、设置引用计数为 1、把页号写进上一级；最后通过 `KADDR` 把下一级页表的物理地址转成内核虚拟地址，继续往下走。

区别在于用哪个索引宏和处在第几级。跨分页模式看也是一样：页表遍历本身是同构的过程，Sv32 只是索引位数不同、级数少一级，Sv48 则是再加一级。如果把每一级的位移和掩码放进数组，用一个循环实现，同一套代码就能支持 Sv32/Sv39/Sv48。ucore 固定按 Sv39 展开写成两段，是为了和 `PDX1/PDX0/PTX` 宏以及三级页表布局一一对应，读起来更直观。

#### 4.5.3 查找与分配是否应该拆开

合并写法的好处：调用方只面对一个接口，`page_insert()` 建映射时不需要先查再建；`create` 参数把只查和查并建统一起来，`get_page()`、`page_remove()` 传 0 即可；也不用维护两套遍历逻辑。

缺点：一个函数承担两件事，职责不单一；只读路径必须记得传 `create=0`，否则会悄悄分配页表；中途失败要回滚本次已建的中间页表（`get_pte()` 里撤销 `new_table` 的逻辑就是代价），容易遗漏；查找和分配也难以分别测试。

是否有必要拆开：`create` 的含义写清楚、失败回滚没有漏，其实也没有必要拆开，当然拆开写也可以，一个函数只负责找到页表项，不分配任何东西，另一个函数负责在需要时分配中间的页表页。

---

## 五、实验测试与结果分析

### 5.1 测试方法

整机测试使用 lab4 自带的两条命令：

```bash
make grade
make qemu
```

`make grade` 会先把 `code/` 复制到临时目录 `/tmp/lab4_grade`，用 `tools/inject.py` 注入 `tools/test_lab4.c`，然后通过 `tools/grade.sh` 分别构建并运行三项检查：

- `[Test PMM] PASS`：`test_lab4_pmm_basic()` 检查 `page_insert()` / `page_remove()` 的基本路径、同页改权限、别名映射和重复删除；
- `[Test Process Create] PASS`：`test_lab4_process_create()` 检查 `idleproc` / `initproc` 的 PID、状态、内核栈、`parent`、`mm`、`context` 等字段；
- `[Test Schedule] PASS`：`test_lab4_schedule()` 创建两个测试线程，反复置 `need_resched` 并调用 `schedule()`，要求两个线程都真正运行过，同时检查 `initproc` 的打印。

### 5.2 功能模块一实现检查与验证

功能模块一在运行了 14 组检查，覆盖：

| 组 | 检查内容 |
| --- | --- |
| 1 | 建立映射并核对权限位、引用计数和 TLB 失效 |
| 2 | 同一页只改权限：引用计数不变、不释放 |
| 3 | 同一物理页的别名映射与新页替换 |
| 4 | 替换最后一个引用时旧页被释放 |
| 5 | 删除不存在的映射：不分配、不释放、不失效 TLB |
| 6 | 重复删除同一地址：第二次是空操作 |
| 7 | 不同 `PDX1/PDX0/PTX` 索引下的多级页表查找 |
| 8 | 第一级页表分配失败 |
| 9 | 第二级页表分配失败后的回滚与重试 |
| 10 | 分配失败不破坏已有映射 |
| 11 | PCB 在脏内存上的初始化 |
| 12 | PCB 分配失败 |
| 13 | 最佳适配分配器的尾部插入 |
| 14 | 尾部释放后的相邻块合并 |

运行命令与结果：

```text
python tools/run_lab4_a_checks.py
...
14/14 host checks passed.
Host C checks passed. RISC-V/QEMU execution is a separate check.
```

整机验证中，`make grade` 的 `[Test PMM] PASS` 也覆盖了 `page_insert()` / `page_remove()` 的基本路径。

### 5.3 B 部分验收：`make qemu` 运行核对
按上述实现构建后运行 `make qemu`，得到的验收截图如下，可作为本模块的运行证据：
![验收截图](image.png)
将截图逐段与模块契约对齐：
**A 的接口已被正确衔接。** 截图末段连续打印 `check_vma_struct() succeeded!`、`check_vmm() succeeded.`、`alloc_proc() correct!`，说明 `proc_init` 调用 A 实现的 `alloc_proc` 后其内置 memcmp 通过`state=PROC_UNINIT`、`pid=-1`、`kstack=0`、`tf=NULL`、`mm=NULL`、`pgdir=boot_pgdir_pa`、`context` 与 `name` 全零的初值约定完全成立。
**B 模块正向路径无任何 panic。** `alloc_proc() correct!` 之后紧接 `++ setup timer interrupts`，意味着 `proc_init` 内的两条 `assert(idleproc->pid==0 && initproc->pid==1)` 与 `assert(initproc != NULL)` 全部通过——反推出 `kernel_thread → do_fork → setup_kstack → copy_mm → copy_thread → get_pid → hash_proc → list_add → wakeup_proc` 全链未触发 `panic("create init_main failed.")`，也未触发任何 `bad_fork_cleanup_*` 失败分支。

### 5.4 复现方法

在 WSL 中进入仓库的 `code` 目录：

```bash
make grade
make qemu
```

执行 `make grade`，三项测试全部通过：

![make grade 验收截图](image-C-grade.png)

执行 `make qemu`：

![make qemu 验收截图](image-C-qemu.png)

关键输出：

```text
this initproc, pid = 1, name = "init"
To U: "Hello world!!".
To U: "en.., Bye, Bye. :)"
```

---

## 六、实验总结与收获

### 6.1 本实验的重要知识点及其与操作系统原理的联系

| Lab4 中的实现 | 对应的 OS 原理知识点 | 联系与区别 |
| --- | --- | --- |
| `mm_struct` / `vma_struct` | 进程地址空间与虚拟内存区域 | `mm_struct` 描述一个地址空间，`vma_struct` 描述其中一段连续区域；本实验只建立结构和检查，采用预映射，没有缺页时按需扩展。 |
| `page_insert()` / `page_remove()` | 页表映射的建立与撤销 | 映射不只是写页表项，还要维护物理页引用计数和 TLB；同一物理页可以有多个虚拟地址（别名），删除一个映射不一定释放物理页。 |
| `get_pte()` 的 `create` 参数与回滚 | 多级页表的按需建表 | 查找和建表合并在一个函数里，失败时必须只回滚本次新建的中间页表；这体现了“页表页也是资源”的观点。 |
| Sv39 的 `PDX1/PDX0/PTX` | 多级页表与地址翻译 | Sv39 把 39 位虚拟地址切成 9+9+9+12；每一级页表项指向下一级页表或最终物理页；Sv32/Sv48 只是级数和索引位数不同。 |
| `alloc_proc()` | 进程控制块（PCB） | PCB 是进程/线程在内核中的唯一代表；分配后必须把所有字段置于安全状态，否则后续调度、释放会使用脏数据。 |
| `proc_struct` 的 `kstack` / `tf` / `context` / `pgdir` | 内核栈、中断帧、切换现场、页表根 | 四者分别服务于“内核栈”“Trap 返回”“上下文切换”“地址空间切换”；`context` 只保存 14 个被调用者保存寄存器，`tf` 保存完整 Trap 现场。 |
| `proc_init()` 的 idleproc / initproc | 0 号线程与 1 号线程 | `idleproc` 复用启动栈，是调度器的保底线程；`initproc` 通过 `kernel_thread()` 创建，是第一个真正执行函数的线程。 |
| `kernel_thread()` / `copy_thread()` | 线程首次运行的现场构造 | 线程不是“从 main 开始”，而是从 `kernel_thread_entry` 开始；`s0/s1` 传函数和参数，`epc` 指向入口，`context.ra` 指向 `forkret`。 |
| `schedule()` 的轮转与 idleproc 回退 | 调度策略与就绪队列 | 本实验只用一条 `proc_list` 做轮转，当前线程不是 idleproc 时从下一个节点开始，找不到就回退 idleproc；真实系统还会区分优先级、时间片、睡眠队列。 |
| `proc_run()` 的 `current` / `satp` / `switch_to` | 进程切换与地址空间切换 | 切线程不只是换寄存器，还要换页表根和 TLB；三者必须在关中断临界区内一起完成，否则会出现半切换状态。 |
| `switch_to()` 只保存 14 个寄存器 | 调用者保存 / 被调用者保存 | 线程切换发生在函数调用内部，编译器负责调用者保存寄存器，`switch_to()` 只负责被调用者保存寄存器；这是“利用编译器的调用约定减少切换开销”的典型例子。 |
| `forkret` / `forkrets` / `__trapret` / `sret` | 上下文切换与 Trap 返回的衔接 | 新线程第一次运行要同时走“上下文恢复”和“Trap 返回”两套机制；`switch_to` 恢复 `context`，`__trapret` 恢复 `trapframe`，`sret` 完成特权级返回。 |
| `local_intr_save/restore` | 临界区与中断屏蔽 | 保存旧 `SIE` 状态再恢复，支持嵌套；单核上关中断能保证链表、`current`、`satp` 的原子更新，但不能替代多核锁。 |

### 6.2 OS 原理中很重要、但本实验没有对应上的知识点

- **用户态与系统调用**：本实验只有内核线程，没有用户进程、用户栈、特权级切换和 `ecall` 系统调用分发。
- **独立用户地址空间与 `fork` / `exec`**：本实验的内核线程共享内核地址空间，没有复制用户页表、没有写时复制（COW），也没有 `exec` 替换地址空间。
- **缺页异常与按需分页**：本实验采用预映射，`check_pgfault()` 没有启用；没有“访问未映射页 → 分配页 → 补页表 → 重试”的路径。
- **页面置换与交换空间**：没有 LRU/Clock 等置换算法，也没有把页写回磁盘的 swap。
- **进程睡眠、等待队列与同步原语**：`PROC_SLEEPING` 状态和 `wakeup_proc()` 的框架存在，但本实验没有实现 `do_sleep()`、信号量、互斥锁、条件变量。
- **进程退出与回收**：`do_exit()` 仍然是 `panic`，没有僵尸状态、父进程 `wait`、资源回收。
- **多核调度与负载均衡**：本实验是单 hart，`schedule()` 和 `proc_run()` 只用关中断保护，没有 per-CPU 运行队列、IPI、跨核 TLB shootdown。
- **优先级、时间片与实时调度**：本实验是简单的轮转，没有优先级、时间片递减、CFS/实时调度类。
- **文件系统与设备驱动**：没有打开文件、文件描述符、块设备、网络等资源管理。

### 6.3 实验收获

通过这次实验，我们把“物理页 → 页表映射 → 地址空间描述 → PCB → 线程创建 → 调度 → 上下文切换”串成了一条完整的链。实现中最容易出错的地方不是某一个函数本身，而是函数之间的约定：`get_pte()` 返回的是页表项的内核虚拟地址，`pgdir` 保存的是物理地址，`context` 只保存 14 个寄存器，`trapframe` 放在内核栈顶端，`satp` 的写法必须用 Sv39 模式位。
