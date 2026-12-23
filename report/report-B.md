# Lab6 B 部分　进程迁移与调度算法

**负责人**　2411294

B 部分承接 Lab4/Lab5 的进程机制，在 Lab6 调度框架中恢复 PCB、线程切换、用户程序装载、地址空间复制及进程退出回收；实现 RR 并扩展 FIFO、SJF、固定优先级和 Stride 调度，使用评分测试与 QEMU 负载进行验证。

## 1 进程功能迁移

| 功能 | 迁移后的行为 |
| --- | --- |
| PCB 与内核线程 | `alloc_proc()` 初始化旧 PCB 字段及 Lab6 的 `rq`、`run_link`、时间片、Stride 和优先级字段；`kernel_thread()`、`copy_thread()` 准备入口、陷阱帧和上下文。 |
| 上下文切换 | RISC-V `switch_to` 保存旧线程的 `ra`、`sp`、`s0`–`s11`，再恢复新线程的同一组寄存器。`proc_run()` 同步更新 `current` 与页表后切换。 |
| 用户程序装载 | `load_icode()` 检查 ELF 段范围和入口，建立 VMA、分配并清零用户页、复制段数据并建立用户栈；`do_execve()` 在新地址空间准备成功后再替换旧地址空间。 |
| 地址空间复制 | `copy_mm()` 对 `CLONE_VM` 增加共享 mm 引用；普通 fork 经 `dup_mmap()` 复制 VMA，并用 `copy_range(..., share=0)` 深拷贝用户页。该路径不依赖未实现的 COW page-fault 处理。 |
| 退出及回收 | `do_exit()` 切回内核页表、释放最后一个地址空间引用、通知父进程并将子进程交给 init；`do_wait()` 复制退出码并释放僵尸进程的内核栈和 PCB。 |

相关实现见 [proc.c](../code/kern/process/proc.c)、[proc.h](../code/kern/process/proc.h)、[switch.S](../code/kern/process/switch.S) 和 [vmm.c](../code/kern/mm/vmm.c)。

## 2 调度模块

### 2.1 RR 调度接口

RR 通过 `struct sched_class` 的五个回调提供策略行为。其就绪队列是循环双向链表：头节点是哨兵，进程的 `run_link` 嵌入 PCB。

| 接口 | 实现和队列操作 |
| --- | --- |
| `RR_init(rq)` | `list_init(&rq->run_list)` 建立空哨兵链表；将 `proc_num` 清零、Stride 堆置空、时间片上限设为 `MAX_TIME_SLICE`。 |
| `RR_enqueue(rq, proc)` | 断言进程当前未属于队列且链表节点为空；若时间片尚未初始化或超出上限，则重置为完整时间片。用 `list_add_before(&rq->run_list, &proc->run_link)` 插到哨兵前，也就是队尾；更新 `proc->rq` 和 `proc_num`。 |
| `RR_dequeue(rq, proc)` | 断言进程确实属于该队列且节点已链接；以 `list_del_init()` 摘链并重新初始化节点，清空 `proc->rq`，递减非零队列计数。重新初始化可让之后的入队检查可靠。 |
| `RR_pick_next(rq)` | 空链表返回 `NULL`；否则把 `run_list` 的第一个节点通过 `le2proc(..., run_link)` 转回 PCB。这里仅选择、不摘链，摘链由通用调度器调用 `dequeue()` 完成。 |
| `RR_proc_tick(rq, proc)` | 只对正数时间片递减；减到零时设置 `need_resched`。不允许负数继续递减，避免溢出或把过期预算误当有效时间片。 |

关键链表操作的效果如下：

```c
/* 队尾插入：新进程不会越过已经等待的进程 */
list_add_before(&rq->run_list, &proc->run_link);

/* 队首选择：pick_next 不修改链表 */
struct proc_struct *next =
    le2proc(list_next(&rq->run_list), run_link);

/* 删除并复位节点，确保后续可再次入队 */
list_del_init(&proc->run_link);
```

队列计数只在成功入队/出队时改变；空队列不解引用首节点；重复入队、错误队列出队和重复出队由断言尽早发现。`idleproc` 不入普通运行队列。`MAX_TIME_SLICE` 当前为 5 个 tick，时钟每 10 ms 到期一次，因此一个 RR 时间片最多约 50 ms。

### 2.2 Lab5 与 Lab6 的 `schedule()` 对照

Lab5 的 `schedule()` 从 `proc_list` 的当前节点之后开始循环扫描，找到 `PROC_RUNNABLE` 进程；Lab6 保留 `schedule()` 作为通用入口，但将策略决策交给运行队列和 `sched_class`：

| 比较点 | Lab5 | Lab6 |
| --- | --- | --- |
| 候选进程来源 | 每次调度从全局 `proc_list` 扫描，检查状态 | 唤醒时入队；调度时由当前策略的 `pick_next()` 选择 |
| 策略位置 | 扫描顺序写死在 `schedule()` 中 | 入队、选择、时间片行为封装在调度类回调 |
| 当前进程继续运行 | 链表扫描可能再次选到当前进程 | 若当前仍是 `PROC_RUNNABLE`，先重新入队；RR 会将其放到队尾 |
| 空队列行为 | 扫描一圈后选择 `idleproc` | `pick_next()` 返回 `NULL` 时选择 `idleproc` |
| 队列一致性 | 只依赖进程状态和全局进程链表 | `rq`、`run_link`、`proc_num` 显式表示排队关系，选中后必须 `dequeue()` |

Lab6 不能只把 Lab5 的链表扫描原样保留：RR 需要维护到达顺序和队尾轮转；Stride 需要按步进值而非 PID 链表位置选进程。若时间片耗尽的当前进程没有重新入队，它会从候选集合中丢失；若选中后没有出队，后续调度可能重复链接同一个 `run_link`，破坏链表或触发断言。阻塞和退出的进程也不能重新入队，否则调度器会选中不可运行的 PCB。

Lab6 入口的核心路径是：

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

`schedule()` 在关中断期间维护上述状态，并只在 `next != current` 时调用 `proc_run()`。对照代码可见 Lab5 的状态扫描已被 Lab6 的队列协议替换，策略扩展不必改动上下文切换路径。Lab5 版本可用 `git show lab5:code/kern/schedule/sched.c` 查看；当前实现见 [Lab6 `schedule()`](../code/kern/schedule/sched.c)。

### 2.3 调度器接口与其他策略

| 策略 | 实现 | 适用范围与限制 |
| --- | --- | --- |
| RR | 固定时间片、FIFO 队列尾入队 | 通用交互型任务，响应较均衡；时间片越短切换开销越大。 |
| FIFO | 队尾入队、队首选取，`proc_tick()` 不触发抢占 | 批处理或运行时间相近的任务；长作业阻塞后续短作业，可能产生 convoy。 |
| SJF | 按估计 CPU burst 排序，时间片后更新近期运行估计并重新入队 | burst 可预测时降低平均等待/周转；未知或错误估计会降低效果，长作业可能饥饿。测试程序可提供初始 hint；未提供时由历史运行量估计。 |
| 固定优先级 | 优先级高者排在前面，同级保持 FIFO；时间片到期后重新排序 | 重要任务需要优先服务时适用；低优先级可能饥饿，当前未实现 aging 和 priority inheritance。 |
| Stride | 斜堆选择最小 stride，按优先级决定 stride 增量 | 按权重分配 CPU 份额；相较 RR 更适合公平份额控制，需维护堆和处理计数回绕。 |

每类仍通过 `sched_class` 的 `init/enqueue/dequeue/pick_next/proc_tick` 接入；运行时用 `SCHED_POLICY` 选择类名。新增策略和测试位于 [schedule](../code/kern/schedule) 与 [test_lab6.c](../code/tools/test_lab6.c)。

## 3 提示词

### 3.1 本任务提交的完整用户提示词

以下保留了本任务中的两条用户请求；第一条附带的分工图文字也一并转录，便于复现任务范围。

**原始实现提示词：**

> 阅读操作系统分工，我是B，请你在当前代码框架的基础上，先完成在lab4/lab5中实现的PCB、线程切换、用户程序装载、地址空间复制、进程退出回收的相关函数迁移，然后实现  
> static void RR_init(struct run_queue *rq);  
> static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);  
> static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);  
> static struct proc_struct *RR_pick_next(struct run_queue *rq);  
> static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);  
> 随后执行make grade判断最终得分。然后，实现其他基本调度算法  
> 在 ucore 上实现尽可能多的各种基本调度算法（FIFO、SJF 等），并设计各种测试用例，能够定量分析各种调度算法在不同指标上的差异，说明各调度算法的适用范围。

**随附分工图的任务文字：**

> B：迁移 PCB、线程切换、用户程序装载、地址空间复制和进程退出回收；负责 RR 与 Challenge 1 的三种算法，完成各策略正确性用例、RR 评分记录和算法对比分析。

### 3.2 RR 模块复现提示词

> 在当前 ucore Lab6 框架中实现默认 Round Robin 调度类，遵循 `struct sched_class`，提供 `RR_init`、`RR_enqueue`、`RR_dequeue`、`RR_pick_next`、`RR_proc_tick` 五个回调。使用 `run_queue.run_list` 作为循环双向链表、`proc_struct.run_link` 作为节点，尾部入队、队首选择；维护 `proc_num` 和 `proc->rq`。入队时断言进程不在其他队列，首次入队或时间片非法时设置为 `rq->max_time_slice`；出队时断言队列关系正确，删除并重新初始化节点，避免重复链接；空队列时 `pick_next` 返回 `NULL`。每次 timer tick 只递减正的剩余时间片，归零时设置 `need_resched`，不把 idleproc 放进队列。保持现有调度框架和上下文切换行为不变。增加测试覆盖空队列、正常入队/选择/出队、计数一致和时间片耗尽；通过断言防护重复入队和错误队列出队；编译后运行 `make grade`，报告实际结果。

## 4 QEMU 调度现象与评分

`make grade` 通过后，评分测试输出如下：

```text
lab6 injection complete
priority:                (3.1s)
  -check result:                               -RR Scheduler:                             OK
  -Stride Scheduler:                         OK
OK
  -check output:                             OK
Total Score: 60/60
```

QEMU 中启动日志先显示 `sched class: RR_scheduler`，随后 RR、Stride、FIFO、SJF 和固定优先级的队列测试均通过。课程 `priority` 测试创建多个不同权重的 CPU-bound 子进程；RR 中同一时刻只有一个 hart 执行，当前进程用完 5 个 tick 后请求重调度，仍可运行的进程被放到队尾，等待进程依次获得 CPU。子进程结束时父进程从 `waitpid()` 睡眠状态被唤醒并回收退出码。

另用公共 benchmark 比较五种策略、三类负载，共 15 组单 hart QEMU 运行。Mixed 长短任务中，RR 的平均等待/响应/周转为 92.5/55.0/160.0 ms；FIFO 为 137.5/137.5/205.0 ms，体现短任务可能排在长作业后面；带已知 burst hint 的 SJF 为 42.5/42.5/107.5 ms。Weighted 工作负载中优先级和 Stride 会改变任务获得 CPU 的次序。完整指标和复现命令见第 5 节。

课程评分在 100 tick 的诊断结束标记处会提前停止，第一次运行时 priority 用户任务尚未全部退出；将该测试结束标记间隔延至 300 tick 后，所有评分检查通过。时钟仍每 10 ms 触发，不改变 RR 的 5 tick 时间片。

## 5 Challenge 1 对照测试

[user/sched_bench.c](../code/user/sched_bench.c) 生成 equal、mixed、weighted 三类负载；[sched_bench.py](../code/tools/sched_bench.py) 复制干净源码、按 `SCHED_POLICY` 编译并启动单 hart QEMU，从就绪/切换记录计算等待、响应、周转时间和切换数。

| 负载 | CPU 工作量（迭代） | 优先级 | SJF burst hint（tick） |
| --- | --- | --- | --- |
| `equal` | 3000 万 × 4 | 1、1、1、1 | 8、8、8、8 |
| `mixed` | 6000 万、500 万、1000 万、2500 万 | 1、1、1、1 | 16、2、3、7 |
| `weighted` | 3000 万 × 4 | 1、2、4、8 | 8、8、8、8 |

测试时间精度为 10 ms。等待时间累计进程处于就绪队列的 tick；响应时间为首次被调度减首次就绪；周转时间为退出减首次就绪。一次运行的均值如下，单位 ms；切换数仅统计 worker 窗口内不同进程之间的实际切换：

| 负载 | 策略 | 等待 | 响应 | 周转 | 切换 |
| --- | --- | ---: | ---: | ---: | ---: |
| equal | RR | 200.0 | 80.0 | 280.0 | 9 |
| equal | FIFO | 125.0 | 125.0 | 205.0 | 5 |
| equal | SJF | 25.0 | 25.0 | 102.5 | 7 |
| equal | 固定优先级 | 202.5 | 80.0 | 282.5 | 12 |
| equal | Stride | 235.0 | 80.0 | 327.5 | 11 |
| mixed | RR | 92.5 | 55.0 | 160.0 | 11 |
| mixed | FIFO | 137.5 | 137.5 | 205.0 | 5 |
| mixed | SJF | 42.5 | 42.5 | 107.5 | 7 |
| mixed | 固定优先级 | 97.5 | 55.0 | 172.5 | 11 |
| mixed | Stride | 102.5 | 60.0 | 175.0 | 9 |
| weighted | RR | 200.0 | 80.0 | 280.0 | 9 |
| weighted | FIFO | 125.0 | 125.0 | 205.0 | 5 |
| weighted | SJF | 27.5 | 27.5 | 107.5 | 7 |
| weighted | 固定优先级 | 167.5 | 105.0 | 252.5 | 9 |
| weighted | Stride | 207.5 | 80.0 | 292.5 | 9 |

复现一组策略及负载，或者对已有串口日志重新统计：

```bash
cd code
python3 tools/sched_bench.py run --policy sjf_sched_class --workload mixed --log /tmp/sjf-mixed.serial
python3 tools/sched_bench.py report /tmp/sjf-mixed.serial
```

策略名为 `default_sched_class`、`fifo_sched_class`、`sjf_sched_class`、`priority_sched_class` 和 `stride_sched_class`。实验日志当时保存在 `/tmp/lab6-sched-results-v2/`。SJF hint 是已知运行时间的受控输入，代表理想估计时的行为；未知任务依赖运行历史学习，不应把该组结果直接当成任意 workload 的性能保证。上述为单次样本且 tick 粒度较粗，公平性、饥饿、交互任务和 I/O 负载仍需重复实验及增加其他 workload。

### Round Robin 的取舍

RR 不要求事先知道任务运行时间；每个就绪任务轮流获得至多一个时间片，因而能限制单个 CPU-bound 任务连续占用 CPU 的时间，交互负载下响应通常比非抢占 FIFO 更均衡。代价是时钟中断、队列维护和上下文切换；任务很多或时间片很短时，这些开销会占用更多 CPU。RR 也不区分任务重要性或 burst 长短，不能保证最小平均周转时间。

时间片变小，响应上限通常下降、轮转更频繁，但切换成本和缓存扰动增加；时间片变大，切换开销减少、CPU-bound 吞吐可能提高，却会延迟其他进程响应，逐渐接近 FIFO。若时间片大于大多数任务的 CPU burst，许多任务会在被抢占前主动阻塞或退出，较少发生有效轮转；若时间片远小于任务的计算段，则可能出现大量无助于进度的切换。当前 5 tick（约 50 ms）只是实验设置，不是对所有平台和任务都最优的值。

## 6 拓展思考：优先级 RR 与多核

若要让 AI 生成优先级 RR，提示词应明确优先级方向、抢占语义、同级顺序和饥饿处理，而非只说“支持优先级”：

> 在 ucore 的 `sched_class` 框架中实现可抢占的优先级 Round Robin。高数值表示高优先级；选择最高优先级的就绪进程，同级任务按 FIFO 队列轮转并各自使用独立时间片。高优先级任务唤醒时，若当前任务优先级低于它，立即设置当前任务 `need_resched`，并保证在安全的中断/陷阱边界调度。定义低优先级防饥饿策略（例如 aging），说明优先级变化时如何重新排队。覆盖同级顺序、不同优先级先后、唤醒抢占、时间片重置、阻塞/退出移出队列、aging 和队列计数等测试；列明锁和中断约束，确保 enqueue/dequeue 与优先级更新原子一致。

当前的 [priority_sched_class](../code/kern/schedule/default_sched_priority.c) 是单队列静态优先级调度：高优先级排在队首，同优先级按 FIFO，进程时间片耗尽后重排；`wakeup_proc()` 不会因更高优先级任务唤醒而立刻抢占当前任务，因此它不是严格的“唤醒即抢占”优先级 RR，也没有 aging。

当前实现不支持多核。调度框架使用全局 `rq` 和 `current`，普通链表与 `proc->rq` 没有跨核锁保护，`local_intr_save()` 只关闭本核中断；多个 hart 并发入队、出队或选择时会产生链表竞争和重复运行。多核提示词还应要求：

- 每 hart 独立的 `current`、idle 线程和运行队列，定义明确的 CPU 到队列映射及进程亲和性。
- 每个队列使用自旋锁，规定锁顺序、关中断区间和锁外调用边界；进程迁移时原子地从源队列移除并加入目标队列。
- 远端队列出现高优先级任务时用 IPI 通知目标 hart 重调度；处理通知与进程退出、睡眠、迁移的竞态。
- 实现并测试负载均衡、队列计数和运行状态一致性，覆盖并发唤醒、跨核迁移、同时抢占及单 hart 回退。

单纯增加 `volatile` 或关闭本地中断不能替代跨核同步；多核实现必须从每核队列和锁协议开始设计。
