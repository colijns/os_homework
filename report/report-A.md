# Lab6 A 部分　前置迁移与调度框架

**负责人**　2411795

A 部分承接物理页、页表、Trap 和系统调用，完成 Lab6 的 PCB 初始化、时钟节拍接入、通用调度逻辑及公共测试。前置实现以 Lab5 的基础整合提交 `7be6653` 为对照。地址空间复制沿用该版本的普通页复制，Lab5 的 COW 对照提交是 `58db471`。

## 1 前置迁移

| 入口 | 迁移后的行为 |
| --- | --- |
| [物理页分配](../code/kern/mm/default_pmm.c) | 接入已有的 Best-Fit 分配器。分配时从足够大的块中选最小块，回收时合并物理地址相邻的空闲块。 |
| [页表](../code/kern/mm/pmm.c) | 从设备树确定内存范围，预留内核和页描述符占用的空间。恢复三级页表查找、叶项引用计数、普通页复制和空页表回收。 |
| [Trap 汇编入口](../code/kern/trap/trapentry.S) | 使用 `sscratch` 区分用户栈和内核栈。把保存的帧地址传给 `trap()`，按 `SPP` 恢复 `sscratch`，最后恢复 `sp` 并由 `sret` 返回。 |
| [内核系统调用](../code/kern/syscall/syscall.c)与[用户库](../code/user/libs/syscall.c) | 用 RV64 的 `a0–a5` 传递调用号和参数。内核检查调用号、处理函数和涉及用户地址的缓冲区，保留 Lab6 的时间和优先级接口。 |

以 `waitpid(pid, &status)` 为例，用户库在 `a0` 放调用号，在 `a1` 和 `a2` 放 PID 和状态地址。Trap 入口保存现场，`exception_handler()` 把 `epc` 前移 4 字节。内核从同一份帧取参数，并把结果写回 `a0`。

```c
uint64_t arg[] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
tf->gpr.a0 = syscalls[num](arg);
```

`sys_wait()` 先核对 VMA 和实际页表项的写权限，再进入进程侧的 `do_wait()`。在 QEMU 测试中，`badarg` 拒绝了非法输出地址，随后使用有效地址读回了退出码。

## 2 功能模块一的规格与提示词

### 2.1 PCB 初始化

旧的 PCB 字段沿用基础版本。新 PCB 创建后属于 `PROC_UNINIT`，由后续唤醒流程决定何时入运行队列。两个调度容器的节点分别初始化，默认优先级设为 1。

```c
proc->rq = NULL;
list_init(&proc->run_link);
proc->time_slice = 0;
skew_heap_init(&proc->lab6_run_pool);
proc->lab6_stride = 0;
proc->lab6_priority = 1;
```

`time_slice` 为 0，表示首次入队时由调度类分配时间片。测试副本在 `proc_init()` 中分配一个 PCB 并断言以上字段，成功时输出 `LAB6_A_PCB_PASS`。 [实现](../code/kern/process/proc.c#L85) · [串口日志](A/qemu-regressions.log)

**复现提示词**

> 以 Lab6 教师骨架和 Lab5 基础整合提交 `7be6653` 为输入，在 `kern/process/proc.c` 的 `lab6 function1-1` 标记处完成 `alloc_proc()`。保留 `PROC_UNINIT`、PID、页目录、原有链表节点等旧字段的初始化。有分配失败时返回空指针。成功时将 `rq` 清空，初始化 `run_link` 和 `lab6_run_pool`，将 `time_slice` 和 `lab6_stride` 置零，设置与优先级接口相容的默认优先级。列出六项可验证的不变量，并检查分配结束时 PCB 尚未入队。

### 2.2 时钟中断

时间片消耗属于当前调度类。时钟入口重设下一次事件、累计全局节拍，再把这次节拍交给当前进程对应的调度逻辑。

```c
clock_set_next_event();
++ticks;
if (current != NULL)
{
    sched_class_proc_tick(current);
}
```

混合负载实测中，PID 3 在第 2 个 tick 被选中，第 7 个 tick 切换给 PID 4。PID 3 在切出时仍为 `ready`，正好用了 5 个节拍。第 19 个 tick 再次选中 PID 3，随后继续完成工作。 [实现](../code/kern/trap/trap.c#L98) · [混合负载日志](A/bench-mixed.log)

**复现提示词**

> 在 `kern/trap/trap.c` 的 `lab6 function1-2` 标记处实现 `interrupt_handler()`。识别 `IRQ_S_TIMER` 后先安排下一次时钟事件，再累加 `ticks`。当 `current` 非空时调用 `sched_class_proc_tick(current)`。保持已有的周期诊断和异常中断处理。沿 `trap()` 找到返回用户态前检查 `need_resched` 的位置，并沿空闲线程的循环检查第一次被唤醒的任务如何得到 CPU。

### 2.3 调度框架接入

教师骨架保留了 `schedule()` 的迁移位置。Lab5 根据 `proc_list` 中的状态选人，Lab6 先维护运行队列，再经调度类取出下一个可运行进程。

**复现提示词**

> 对照 Lab5 的 `schedule()` 和 Lab6 的 `sched_class`，在关中断期间清除当前进程的 `need_resched`，按状态重新入队，经 `pick_next` 和 `dequeue` 取出下一进程，空队列时选择 `idleproc`。只在新旧进程不同时调用 `proc_run()`，最后恢复原中断状态。默认绑定 `default_sched_class`，给对照实验提供编译时可选择的调度类。将公共测试的记录放在进程就绪和实际切换的位置，普通构建按教师骨架的入口启动。

## 3 调度框架的六项理解题

### 3.1 `struct sched_class`

| 成员 | 调用时机与作用 |
| --- | --- |
| `name` | `sched_init()` 打印策略名，便于核对运行的调度器。 |
| `init` | 系统启动时准备该策略使用的队列和初始状态。 |
| `enqueue` | 进程被唤醒，或当前进程仍可运行且需要重新等候时加入队列。 |
| `dequeue` | 所选进程即将成为当前进程时，从等待集合中摘除。 |
| `pick_next` | 调度时按当前策略寻找下一进程。空集合返回 `NULL`。 |
| `proc_tick` | 每次计时器节拍到来时更新当前进程的运行状态或预算。 |

例如通用框架里的 `return sched_class->pick_next(rq);` 从函数指针调用策略。RR 可在链表上取队首，Stride 可在斜堆上取当前最小项。两者复用同一份唤醒、重调度和上下文切换路径。 [接口](../code/kern/schedule/sched.h) · [调用点](../code/kern/schedule/sched.c)

### 3.2 运行队列结构

Lab5 从 `proc_list` 中按 `PROC_RUNNABLE` 筛选进程。Lab6 为等待运行的进程建立显式的 `struct run_queue`，其中 `run_list` 服务 RR 的队尾入队和队首选取，`lab6_run_pool` 服务 Stride 的最小步进值选取。运行队列通过 `proc_num` 计数，通过 `max_time_slice` 提供时间片上限。PCB 中对应的成员分别是 `run_link` 和 `lab6_run_pool`，`rq` 记录当前排队关系。实际入队使用哪种组织形式由当前策略决定。 [运行队列](../code/kern/schedule/sched.h) · [PCB](../code/kern/process/proc.h)

### 3.3 `sched_init()`、`wakeup_proc()` 和 `schedule()`

`sched_init()` 绑定策略、指定运行队列及时间片上限并调用 `init`。`wakeup_proc()` 在关中断区间内清除等待原因、置为可运行，按条件将非当前进程交给 `enqueue`。`schedule()` 把可继续运行的旧进程交回队列，再选取下一进程。空队列时选 `idleproc`。例如一个已经阻塞在 `waitpid()` 的父进程只有在被唤醒后才会重新成为候选。

```c
current->need_resched = 0;
if (current->state == PROC_RUNNABLE)
{
    sched_class_enqueue(current);
}

struct proc_struct *next = sched_class_pick_next();
if (next != NULL)
{
    sched_class_dequeue(next);
}
else
{
    next = idleproc;
}
```

`next->runs` 记录被选中的次数。`next != current` 才发生实际切换，因此公共测试把切换计数放在进入 `proc_run()` 的分支。 [实现](../code/kern/schedule/sched.c)

### 3.4 从启动到调度器就绪

`kern_init()` 先初始化物理内存、中断入口和虚拟内存，再调用以下入口。系统在 `proc_init()` 创建进程之前已经选定调度类并初始化运行队列。启动时的 `sched class: RR_scheduler` 可用于核实实际绑定的类。

```c
sched_init();
proc_init();
clock_init();
intr_enable();
cpu_idle();
```

默认构建将 `SCHED_POLICY` 设为 `default_sched_class`。`sched_init()` 执行 `sched_class = &SCHED_POLICY;` 和 `sched_class->init(rq);`。 [启动代码](../code/kern/init/init.c) · [初始化代码](../code/kern/schedule/sched.c#L59)

### 3.5 从时钟中断到切换

```mermaid
flowchart TD
    A["S 态定时器中断"] --> B["interrupt_handler 重设时钟并增加 ticks"]
    B --> C["sched_class_proc_tick(current)"]
    C --> D{"当前是 idleproc 吗"}
    D -->|是| E["设置 need_resched"]
    D -->|否| F["调度类 proc_tick 更新时间片或运行量"]
    F --> G{"本策略请求重新调度吗"}
    G -->|是| E
    G -->|否| H["恢复被中断的执行"]
    E --> I["返回用户态前检查标志，或由 cpu_idle 检查"]
    J["阻塞等主动调度点"] --> K["schedule 清除 need_resched"]
    I --> K
    K --> L{"旧进程仍可运行且非 idleproc 吗"}
    L -->|是| M["enqueue 旧进程"]
    L -->|否| N["pick_next"]
    M --> N
    N --> O{"队列中选到进程吗"}
    O -->|是| P["dequeue 下一进程"]
    O -->|否| Q["选择 idleproc"]
    P --> R["若新旧进程不同则 proc_run"]
    Q --> R
```

`need_resched` 记录待处理的请求。以 RR 为例，运行中的进程只剩一个节拍时，`proc_tick` 消耗余量并请求调度。用户态陷入路径在 `trap()` 的退出检查中处理这个请求。内核态中断先返回原来的内核执行路径，空闲循环或主动调度点仍可调度。 [Trap 返回](../code/kern/trap/trap.c#L163) · [调度逻辑](../code/kern/schedule/sched.c#L99)

### 3.6 怎样切换算法

新增一种算法时实现五个回调，并以一个全局 `struct sched_class` 对象提供它们。公共跑测工具将对象名作为 `SCHED_POLICY` 传给构建，`sched_init()` 绑定并初始化它。临时测试中用 `lab6_fixture_alt_class` 验证了选择机制，启动日志确实打印 `lab6_fixture_alt`。正式联调使用各策略实现提供的类名。 [策略选择](../code/kern/schedule/sched.c#L12) · [切换测试日志](A/bench-weighted.log)

## 4 Challenge 1 公共对照测试

[`user/sched_bench.c`](../code/user/sched_bench.c) 创建四个 CPU 密集型进程，提供三种固定工作负载。[`tools/sched_bench.py`](../code/tools/sched_bench.py) 在独立副本中构建并以单 hart 启动 QEMU，然后从串口记录计算指标。

| 负载 | 循环次数 | 优先级 |
| --- | --- | --- |
| `equal` | 每项 3000 万 | 1、1、1、1 |
| `mixed` | 6000 万、500 万、1000 万、2500 万 | 1、1、1、1 |
| `weighted` | 每项 3000 万 | 1、2、4、8 |

响应时间从首次就绪算到首次被选中，周转时间算到退出触发最后一次切出。等待时间只累计在运行队列等候的区间。统计窗口从第一个测试进程就绪，到最后一个测试进程退出，按新旧进程不同的事件计实际切换次数。时间按本实验时钟的 10 ms 粒度换算。`weighted` 中各进程在首次运行时设置自身优先级，涉及首次分派优先级和 SJF 运行时间估计的检查由对应策略的专项用例覆盖。

在 WSL 中进入仓库的 `code/` 目录。以本机已验证的工具链跑混合负载，并从原日志重复生成结果。

```bash
export GCCPREFIX=/home/collin/.local/share/ucore-lab5/grade-gcc/usr/bin/riscv64-unknown-elf-
export QEMU=/home/collin/opt/qemu-4.1.1/bin/qemu-system-riscv64
python3 tools/sched_bench.py run --policy default_sched_class --workload mixed --log /tmp/lab6-rr-mixed.log
python3 tools/sched_bench.py report /tmp/lab6-rr-mixed.log
```

合入其他算法后，替换 `--policy` 和日志名，保持负载、工具链和 hart 数一致。记录同一负载下三项时间均值和实际切换次数，便于 B 汇总策略适用场景。

## 5 验证与联调状态

使用 **GCC 10.2.0、QEMU 4.1.1、单 hart**。运行证据来自独立测试副本，副本中用 Lab5 进程生命周期代码和一个最小 RR 类接通 A 的接口。

| 检查 | 结果 |
| --- | --- |
| 教师工程加 A 源码 | A 涉及的 8 个内核和用户库目标文件及压测目标文件编译成功，链接阶段仍需 B 的进程实现和 RR 调度类。 [构建日志](A/a-only-build.log) |
| PCB、页表及用户态路径 | PCB 字段断言通过，`check_pgdir()` 和 `check_boot_pgdir()` 通过。`hello`、`forktest`、`exit`、`yield`、`waitkill`、`badarg`、`pgdir` 达到各自的通过标记。 [串口日志](A/qemu-regressions.log) |
| 三组公共负载 | 工具能生成四个进程的等待、响应、周转时间和切换统计。加权负载同时验证了编译时调度类选择。 [等长](A/bench-equal.log) · [长短混合](A/bench-mixed.log) · [不同优先级](A/bench-weighted.log) |
| 教师评分接入 | `tools/inject.py` 能定位 `sched_init()` 并插入 RR 与 Stride 测试。完整 `make grade` 和各策略间的正式比较待 B/C 合入后复跑。 |

调试中，临时 RR 适配代码第一次链接报 `undefined reference to assert`。补齐 `assert.h` 后重新编译并通过上述用例。测试命令还要考虑构建变量变化，公共工具为每次策略和负载组合新建构建目录，以免沿用上一次的目标文件。

本实验对应进程状态转换、抢占、时间片、保存与恢复处理器状态。`PROC_RUNNABLE` 覆盖当前正在运行和排队等待两种情形，区分它们要结合 `current` 及队列成员关系。多 hart 的运行队列锁、跨核迁移和负载均衡属于进一步扩展，换到多核环境时应重新检查同步边界。
