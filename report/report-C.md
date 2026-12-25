# Lab6 C 部分　Stride 与 CFS 调度算法

**负责人**　2411276 林靖然

C 部分在 A 的调度框架与 B 的进程迁移、RR 之上，完成功能模块三 **Stride Scheduling** 调度算法的完善与验证，以及扩展练习二 **Linux CFS** 单核简化版调度器的实现、专项边界测试和公共负载对照测试，并将默认调度策略切换为 `stride_sched_class`。

## 1 功能模块三：Stride Scheduling

### 1.1 提示词与规格设计

```markdown
[PROMPT]
任务：修改 `kern/schedule/default_sched_stride.c`、`sched.h`、`sched.c`，完成并启用 Stride Scheduling，保留 `//lab6 function3` 标记。
操作要求：必须直接修改实际文件，不破坏现有 RR 及通用 `schedule()` 语义。
输出要求：按以下依赖、接口与规格实现。

[RELY]
- `MAX_TIME_SLICE`（`sched.h`），`le2proc`、`list_init`、`assert`、`current`
- 斜堆：`skew_heap_init`、`skew_heap_insert`、`skew_heap_remove`（`libs/skew_heap.h`）
- 结构体：`sched_class`（含可选 `waking`）、`run_queue`（`lab6_run_pool`、`stride_base`、`proc_num`、`max_time_slice`）、`proc_struct`（`rq`、`lab6_run_pool`、`lab6_stride`、`lab6_priority`、`time_slice`、`need_resched`）

[GUARANTEE]
实现 `proc_stride_comp_f`、`stride_init`、`stride_waking`、`stride_enqueue`、`stride_dequeue`、`stride_pick_next`、`stride_proc_tick`，导出 `stride_sched_class`（允许新增 `static` 辅助函数和 `BIG_STRIDE`）。

[SPECIFICATION]
- `proc_stride_comp_f(a, b)`：用 `(int32_t)(a->lab6_stride - b->lab6_stride)` 处理 32 位无符号回绕比较，返回 `-1`/`0`/`1`。
- `stride_init(rq)`：清空链表、计数、斜堆指针和 `stride_base`，将本策略 `max_time_slice` 设为 `1`。
- `stride_waking(rq, proc, running)`：唤醒入队前将 `proc->lab6_stride` 对齐到 `rq->stride_base`。
- `stride_enqueue(rq, proc)`：断言未入队；若 `proc == current`，按最新优先级以 `stride_base + step` 重算步长；时间片无效或超上限时重置；插入斜堆并递增计数。
- `stride_dequeue(rq, proc)`：断言归属与非空，摘堆、复位节点、清空 `proc->rq` 并递减计数。
- `stride_pick_next(rq)`：空堆返回 `NULL`；否则保存堆顶 `stride_base`，累加 `step = max(1, BIG_STRIDE / max(priority, 1))` 后返回。
- `stride_proc_tick(rq, proc)`：递减正值时间片，归零时置位 `need_resched`。
- 约束：`BIG_STRIDE = 0x7FFFFFFFU`；`sched.c` 默认 `SCHED_POLICY` 设为 `stride_sched_class`，并在 `wakeup_proc()` 入队前对非 `idleproc` 调用 `waking`。
```

这段提示词主要从四个方面把需求交代清楚了，对照最终生成的代码来看也完成了目标：

- **Stride 调度规则**：提示词明确了步长公式 `step = max(1, BIG_STRIDE / max(priority, 1))`、每次挑 `lab6_stride` 最小的进程运行、重入队时如果还是 `current` 就按最新优先级重算步长，以及把策略时间片改成 1 个 tick。AI 生成时单独抽出了 `stride_step()` 统一处理零权重和极大权重下溢，并在 `stride_init()` 和 `stride_enqueue()` 里分别处理了时间片和重算逻辑，和要求一致。
- **运行队列数据结构**：提示词要求直接复用 `libs/skew_heap.h` 里的斜堆接口，用 `rq->lab6_run_pool` 组织就绪进程，入队和出队时同步维护 `proc->rq`、`rq->proc_num` 并复位出队节点。生成代码在 `stride_enqueue()`、`stride_dequeue()` 里都加上了对应断言和节点清理，没有破坏斜堆状态。
- **stride 溢出处理**：提示词规定了 `BIG_STRIDE = 0x7FFFFFFFU`，要求比较时先做 32 位无符号减法再转成 `int32_t` 看正负，同时通过唤醒回调把久睡进程的步进值对齐到 `rq->stride_base`。生成代码在 `proc_stride_comp_f()` 中实现了回绕比较，并在 `stride_waking()` 里做了基准对齐，满足了不变量前提。
- **调度框架接口**：提示词要求保持 `struct sched_class` 的统一接口，在 `sched.c` 中把默认策略切到 `stride_sched_class`，并在 `wakeup_proc()` 入队前跳过 `idleproc` 调用可选的 `waking` 回调。最终实现把斜堆细节完全藏在了 `default_sched_stride.c` 内部，通用 `schedule()` 不需要感知策略实现。

### 1.2 核心函数说明

实现位于 [kern/schedule/default_sched_stride.c](../code/kern/schedule/default_sched_stride.c)。

#### `proc_stride_comp_f(a, b)`

```c
static int
proc_stride_comp_f(void *a, void *b)
{
    // 从斜堆节点反推出对应的进程控制块
    struct proc_struct *proc_a = le2proc((skew_heap_entry_t *)a, lab6_run_pool);
    struct proc_struct *proc_b = le2proc((skew_heap_entry_t *)b, lab6_run_pool);
    // 先做无符号减法再转有符号，避免 32 位回绕时直接比较大小出错
    int32_t difference = (int32_t)(proc_a->lab6_stride - proc_b->lab6_stride);
    return difference < 0 ? -1 : (difference > 0 ? 1 : 0);
}
```

该函数作为斜堆的比较回调。参数 `a` 与 `b` 为嵌入在 PCB 中的 `lab6_run_pool` 节点指针，因此先通过 `le2proc` 获取对应的进程控制块。由于 `lab6_stride` 为持续递增的 32 位无符号整数，发生溢出回绕后直接使用 `<` 比较会产生错误结果。函数先执行无符号减法，再将结果解释为 `int32_t`；只要活跃进程间的真实差值小于 $2^{31}$，差值的符号即可正确反映两者的先后顺序。

#### `stride_init(rq)`

```c
static void
stride_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    // 每个时间片设为 1 个 tick，让短统计窗口内的权重比例更准确
    rq->max_time_slice = 1;
    rq->lab6_run_pool = NULL;
    // 记录上次选中的最小步进值，供唤醒和新进程对齐
    rq->stride_base = 0;
}
```

初始化运行队列时，除清空链表、进程计数与斜堆根指针外，还将本策略的 `max_time_slice` 设为 1 个 tick，以缩短单轮调度粒度、减小短测量窗口（如约 2 秒的 `priority.c`）内的权重分配误差；同时将 `stride_base` 初始化为 0，作为后续新建及唤醒进程对齐步进值的基准。

#### `stride_waking(rq, proc, running)`

```c
static void
stride_waking(struct run_queue *rq, struct proc_struct *proc, struct proc_struct *running)
{
    // 长时间睡眠期间步进值可能已多次回绕，唤醒时直接对齐当前基准
    proc->lab6_stride = rq->stride_base;
}
```

该函数在进程首次唤醒或由阻塞态恢复、即将入队之前调用。若进程长时间处于睡眠状态，其余活跃进程的步进值可能已推进甚至多次回绕；若保留睡眠前的旧值直接入堆，既会破坏有符号差值比较的前提条件，也可能导致唤醒进程长时间独占处理器。因此将其 `lab6_stride` 对齐至当前队列基准 `rq->stride_base`。

#### `stride_step(proc)`

```c
static uint32_t
stride_step(const struct proc_struct *proc)
{
    // 优先级为 0 时按 1 处理，防止除零
    uint32_t priority = proc->lab6_priority == 0 ? 1 : proc->lab6_priority;
    uint32_t increment = BIG_STRIDE / priority;
    // 权重极大导致整除为 0 时至少前进 1，避免步进值停滞
    return increment == 0 ? 1 : increment;
}
```

`stride_step` 将步长计算封装为独立辅助函数，供分派与重新入队两处复用。其中处理了两类边界情况：当 `lab6_priority` 为 0 时按 1 处理，避免触发除零异常；当优先级大于 `BIG_STRIDE` 导致整数除法结果为 0 时，返回下限值 1，确保步进值严格递增、防止进程长期占据处理器。

#### `stride_enqueue(rq, proc)`

```c
static void
stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL);
    // 进程可能在首次获得 CPU 后才设置权重，重新入队前按最新权重重算本轮步长
    if (proc == current)
    {
        proc->lab6_stride = rq->stride_base + stride_step(proc);
    }
    // 仅在时间片耗尽或超过上限时重置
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
```

入队前先断言 `proc->rq == NULL`，防止进程被重复加入运行队列。对于 `proc == current` 的分支，考虑部分用户进程（如 `priority.c` 的子进程）在首次获得处理器后才通过 `lab6_setpriority()` 设置权重，分派时预加的步长仍基于默认权重 1；因此在当前进程重新入队时，按最新权重以 `rq->stride_base + stride_step(proc)` 覆盖预记值，消除首轮分配偏差。随后在时间片无效或超出上限时将其重置，最后插入斜堆并同步更新 `proc->rq` 与 `rq->proc_num`。

#### `stride_dequeue(rq, proc)`

```c
static void
stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0);
    // 从斜堆摘除节点，并将节点指针重新置空复位
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool,
                                         &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    rq->proc_num--;
}
```

出队前先断言进程确实归属于当前运行队列且 `proc_num > 0`，再调用 `skew_heap_remove` 从斜堆中摘除节点。摘除后调用 `skew_heap_init` 复位节点指针，并将 `proc->rq` 置空、`proc_num` 递减，避免后续再次入队时残留旧的堆结构指针。

#### `stride_pick_next(rq)`

```c
static struct proc_struct *
stride_pick_next(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL)
    {
        return NULL;
    }
    struct proc_struct *proc = le2proc(rq->lab6_run_pool, lab6_run_pool);
    // 先记下递增前的最小值，再预加步长；schedule() 返回后会立即 dequeue 该节点
    rq->stride_base = proc->lab6_stride;
    proc->lab6_stride += stride_step(proc);
    return proc;
}
```

斜堆作为小顶堆，其根节点 `rq->lab6_run_pool` 对应当前步进值最小的就绪进程。若队列为空则返回 `NULL`，由通用调度器选择 `idleproc`。队列非空时，通过 `le2proc` 取得目标进程，先将递增前的步进值保存至 `rq->stride_base`，再累加本轮步长 `stride_step(proc)` 并返回。通用 `schedule()` 在获得返回值后会立即调用 `dequeue` 摘除该节点，因此本函数无需额外执行删除与重插操作。

#### `stride_proc_tick(rq, proc)`

```c
static void
stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    // 时间片归零时只打标记，真正的切换留到返回用户态等调度点完成
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}
```

每次时钟中断到来时递减当前进程的剩余时间片；`time_slice > 0` 的判断可避免计数归零后继续下溢。时间片耗尽时不在中断上下文中直接执行切换，而是置位 `need_resched`，待返回用户态等安全调度点时由 `schedule()` 统一完成进程切换。

### 1.3 Stride 溢出分析与比例分配证明

#### 1. 极差不变量：STRIDE_max - STRIDE_min ≤ PASS_max

对调度步数作数学归纳：

- **基础步**：初始时所有活跃进程从相同基准出发，$\text{STRIDE}_{\max} - \text{STRIDE}_{\min} = 0 \le \text{PASS}_{\max}$。
- **归纳步**：设第 $k$ 次调度前满足 $\text{STRIDE}_{\max} - \text{STRIDE}_{\min} \le \text{PASS}_{\max}$。调度器总是选中最小步进值的进程 $P$（其值为 $\text{STRIDE}_{\min}$），将其更新为 $\text{STRIDE}_{\min} + \text{pass}_P$，其余进程不变。记更新后的极值为 $\text{STRIDE}'_{\min}$ 与 $\text{STRIDE}'_{\max}$：
  - 显然 $\text{STRIDE}'_{\min} \ge \text{STRIDE}_{\min}$；
  - 若 $\text{STRIDE}'_{\max}$ 仍来自旧最大值，则 $\text{STRIDE}'_{\max} - \text{STRIDE}'_{\min} \le \text{STRIDE}_{\max} - \text{STRIDE}_{\min} \le \text{PASS}_{\max}$；
  - 若 $\text{STRIDE}'_{\max}$ 为刚更新的 $P$，则 $\text{STRIDE}'_{\max} - \text{STRIDE}'_{\min} \le (\text{STRIDE}_{\min} + \text{pass}_P) - \text{STRIDE}_{\min} = \text{pass}_P \le \text{PASS}_{\max}$。
- **新建与唤醒**：通过 `stride_waking` 将新进程或唤醒进程的步进值设为当前 `rq->stride_base`（即上次选中的 $\text{STRIDE}_{\min}$），不扩大极差，因此不变量持续成立。

#### 2. 32 位无符号整数下 `BIG_STRIDE` 的取值

`lab6_stride` 为 `uint32_t`，有符号 `int32_t` 能精确表示的差值范围为 $[-2^{31}, 2^{31}-1]$。只要任意两进程真实步进值之差满足 $|s_a - s_b| \le 2^{31}-1$，即使发生模 $2^{32}$ 回绕，`(int32_t)((uint32_t)s_a - (uint32_t)s_b)` 的符号与真实差值完全一致。由 $\text{PASS}_{\max} = \lfloor \text{BIG\_STRIDE} / w_{\min} \rfloor$ 且 $w_{\min} = 1$，取：

$$\text{BIG\_STRIDE} = 2^{31} - 1 = \texttt{0x7FFFFFFFU}$$

即可严格保证有符号比较正确。

#### 3. 时间片数目与优先级成正比的说明

设一组长期持续就绪、优先级 $w_i \ge 1$ 固定且每轮用满相同时间片的进程，其步长为 $\text{pass}_i = \max(1, \lfloor B / w_i \rfloor)$（$B = \texttt{0x7FFFFFFFU}$）。经过足够多轮调度后，若进程 $i$ 获得 $n_i$ 个时间片，其累计步进值为 $s_i = s_0 + n_i \cdot \text{pass}_i$。由极差不变量，任意两进程 $i, j$ 满足：

$$|n_i \cdot \text{pass}_i - n_j \cdot \text{pass}_j| \le \text{PASS}_{\max} \le B$$

两端同除以 $n_j \cdot \text{pass}_i$ 得：

$$\left| \frac{n_i}{n_j} - \frac{\text{pass}_j}{\text{pass}_i} \right| \le \frac{B}{n_j \cdot \text{pass}_i}$$

当运行时间足够长（$n_j \to \infty$）时，右端误差项趋于 $0$；在 $w_i \ll B$ 使整数除法舍入可忽略时，有 $\text{pass}_i \approx B / w_i$，从而：

$$\frac{n_i}{n_j} \approx \frac{\text{pass}_j}{\text{pass}_i} \approx \frac{w_i}{w_j}$$

故分配给各进程的时间片数量近似与其优先级成正比。短测量窗口、整数截断和进程阻塞会导致小幅偏差。

---

## 2 扩展练习二：Linux CFS 调度算法

### 2.1 提示词与规格设计

```markdown
[PROMPT]
任务：新建 `kern/schedule/default_sched_cfs.c`，并在 `proc.h`、`sched.h`、`default_sched.h`、`CMakeLists.txt` 中接入 `cfs_sched_class`。
操作要求：必须直接创建和修改实际文件，保留现有 RR 与 Stride，支持 `-DSCHED_POLICY=cfs_sched_class` 切换。
输出要求：仅使用整型运算，按以下依赖、接口与规格实现。

[RELY]
- `MAX_TIME_SLICE`（`sched.h`），`list_init`、`list_empty`、`list_next`、`list_add_before`、`list_del_init`、`le2proc`、`assert`
- 结构体：`run_queue`（`run_list`、`proc_num`、`max_time_slice`、`cfs_min_vruntime`）、`proc_struct`（`rq`、`run_link`、`time_slice`、`lab6_priority`、`cfs_vruntime`、`need_resched`）

[GUARANTEE]
实现 `cfs_init`、`cfs_waking`、`cfs_enqueue`、`cfs_dequeue`、`cfs_pick_next`、`cfs_proc_tick`，导出 `cfs_sched_class`（名称 `"CFS_scheduler"`，允许新增 `static` 辅助函数和 `CFS_UNIT`）。

[SPECIFICATION]
- `cfs_init(rq)`：初始化空链表、`proc_num = 0`、`max_time_slice = MAX_TIME_SLICE`、`cfs_min_vruntime = 0`。
- `cfs_waking(rq, proc, running)`：将落后于 `cfs_min_vruntime` 的 `cfs_vruntime` 提升到基准；若 `running` 领先唤醒者至少 `CFS_UNIT`，置位 `running->need_resched`。
- `cfs_enqueue(rq, proc)`：按 `cfs_vruntime` 升序插入 `run_list`（同值插在已有同值节点之后），更新 `rq` 与计数。
- `cfs_dequeue(rq, proc)`：断言归属与非空，摘链复位、清空 `rq` 并递减计数。
- `cfs_pick_next(rq)`：空队列返回 `NULL`；否则取队首、更新 `cfs_min_vruntime` 并分配满时间片。
- `cfs_proc_tick(rq, proc)`：以 `CFS_UNIT / max(lab6_priority, 1)` 推进 `cfs_vruntime` 并递减时间片；同时考虑当前进程和队首更新 `cfs_min_vruntime`；队列非空且队首 `<=` 当前值或时间片归零时置位 `need_resched`。
- 约束：`CFS_UNIT = 1ULL << 32`。
```

### 2.2 设计取舍与核心函数说明

Linux 原生 CFS 使用红黑树组织 `vruntime` 实现 $O(\log n)$ 插入/删除与 $O(1)$ 取最小节点。本实验在单核教学环境下复用内核已有双向链表 `rq->run_list` 按 `cfs_vruntime` 升序维护：

- **复杂度**：入队顺序查找插入位置为 $O(n)$，取队首（`cfs_first`）和摘除已知节点（`cfs_dequeue`）为 $O(1)$。
- **定点虚拟时间**：定义 `CFS_UNIT = 1ULL << 32`。进程每运行 1 tick，虚拟运行时间增加：

$$\Delta \text{vruntime} = \left\lfloor \frac{2^{32}}{\max(\text{weight}, 1)} \right\rfloor$$

权重越高，虚拟时间增长越慢，在相同的虚拟时间进度下获得成正比的 CPU 时间；64 位无符号计数在 10 ms tick 下无溢出风险。

实现位于 [kern/schedule/default_sched_cfs.c](../code/kern/schedule/default_sched_cfs.c)。

#### `cfs_init(rq)`

```c
static void
cfs_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
    rq->lab6_run_pool = NULL;
    // 队列当前的最小虚拟运行时间基准
    rq->cfs_min_vruntime = 0;
}
```

初始化空双向链表、进程计数及 `cfs_min_vruntime`。时间片上限沿用 `MAX_TIME_SLICE`（5 个 tick）；实际运行期间，一旦队首进程的虚拟运行时间低于或等于当前进程，当前进程将在时钟节拍处理中提前请求重新调度。

#### `cfs_waking(rq, proc, running)`

```c
static void
cfs_waking(struct run_queue *rq, struct proc_struct *proc, struct proc_struct *running)
{
    // 落后于基准的部分补齐至最小虚拟运行时间，防止长期阻塞进程唤醒后饿死其他进程
    if (proc->cfs_vruntime < rq->cfs_min_vruntime)
    {
        proc->cfs_vruntime = rq->cfs_min_vruntime;
    }
    // 当前进程领先唤醒者超过一个完整虚拟时间单位时请求抢占
    if (running != NULL && running->cfs_vruntime > proc->cfs_vruntime &&
        running->cfs_vruntime - proc->cfs_vruntime >= CFS_UNIT)
    {
        running->need_resched = 1;
    }
}
```

进程在唤醒入队前调用该函数。若其睡眠前累计的 `cfs_vruntime` 低于当前队列基准 `rq->cfs_min_vruntime`，则将其提升至基准值，以防止久睡进程长期独占处理器；高于基准的部分保持不变。此外，若当前运行进程的虚拟运行时间领先唤醒者至少一个 `CFS_UNIT`，则置位 `running->need_resched`，请求抢占当前进程。

#### `cfs_enqueue(rq, proc)`

```c
static void
cfs_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    // 顺序查找首个 vruntime 严格大于待插入进程的节点，同值排在后面保证公平轮转
    list_entry_t *pos = list_next(&rq->run_list);
    while (pos != &rq->run_list)
    {
        struct proc_struct *queued = le2proc(pos, run_link);
        if (queued->cfs_vruntime > proc->cfs_vruntime)
        {
            break;
        }
        pos = list_next(pos);
    }
    list_add_before(pos, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}
```

入队前先断言进程未归属任何队列且链表节点为空。由于就绪队列是按 `cfs_vruntime` 升序排列的双向链表，函数自表头顺序扫描至首个虚拟运行时间严格大于待插入进程的节点，并将新节点插入其前。该规则使相同 `cfs_vruntime` 的进程按入队先后顺序排列，避免后入队进程越过先等待的同值进程。插入完成后同步更新 `proc->rq` 与 `rq->proc_num`。

#### `cfs_dequeue(rq, proc)`

```c
static void
cfs_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0 && !list_empty(&proc->run_link));
    // 摘链并把节点恢复成空状态，方便后续再次入队检查
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}
```

出队前通过断言校验进程归属、队列计数及节点状态，随后调用 `list_del_init` 将节点从运行链表摘除并重新初始化，最后清空 `proc->rq` 并将 `rq->proc_num` 递减。

#### `cfs_pick_next(rq)`

```c
static struct proc_struct *
cfs_pick_next(struct run_queue *rq)
{
    struct proc_struct *next = cfs_first(rq);
    if (next != NULL)
    {
        // 选中队首后同步更新最小虚拟时间基准，并补满时间片
        rq->cfs_min_vruntime = next->cfs_vruntime;
        next->time_slice = rq->max_time_slice;
    }
    return next;
}
```

运行链表已按 `cfs_vruntime` 升序维护，因此 `cfs_first(rq)` 返回的队首节点即为虚拟运行时间最小的进程。若队列为空则返回 `NULL`；否则将 `rq->cfs_min_vruntime` 更新为该进程的虚拟运行时间，重置其时间片为 `rq->max_time_slice` 后返回。

#### `cfs_proc_tick(rq, proc)`

```c
static void
cfs_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    // 权重越大，虚拟运行时间增长越慢
    uint32_t weight = proc->lab6_priority == 0 ? 1 : proc->lab6_priority;
    proc->cfs_vruntime += CFS_UNIT / weight;

    // 当前进程不在 run_list 里，计算最小值时要把它和队首一起比较
    struct proc_struct *first = cfs_first(rq);
    rq->cfs_min_vruntime = proc->cfs_vruntime;
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    // 就绪队列为空时无其他竞争进程，允许当前进程继续运行
    if (first == NULL)
    {
        return;
    }
    // 队首虚拟时间已追上或落后于当前进程，更新基准并请求重调度
    if (first->cfs_vruntime <= proc->cfs_vruntime)
    {
        rq->cfs_min_vruntime = first->cfs_vruntime;
        proc->need_resched = 1;
    }
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}
```

每次时钟节拍到来时，函数按 `CFS_UNIT / max(weight, 1)` 递增当前进程的虚拟运行时间，权重越高增长越慢，从而获得更大比例的处理器时间。由于当前运行进程已从 `run_list` 摘除，更新 `cfs_min_vruntime` 时须先以当前进程的 `cfs_vruntime` 作为候选最小值，再与队首进程比较。若就绪队列为空，表明无其他竞争进程，直接返回以允许当前进程继续运行；若队首进程的虚拟运行时间小于或等于当前进程，或当前时间片耗尽，则置位 `need_resched`，等待调度点完成切换。

---

## 3 调试过程与 Bug 修复

在开发与验证过程中定位并修复了以下三类问题：

1. **Bug 1：`priority.c` 初测输出 `1 1 2 3 3`，高权重进程比例偏低**
   - **定位**：检查 [user/priority.c](../code/user/priority.c#L29-L33) 发现，`fork()` 创建的子进程在首次获得 CPU 并进入用户态后才调用 `lab6_setpriority(i + 1)`。在此之前，`stride_pick_next()` 已按默认优先级 `1` 预加了最大步长 `BIG_STRIDE`，导致所有子进程在第一轮就被记上过大的步进值。
   - **解决**：在 `stride_pick_next()` 累加步长前将最小步进值保存到 `rq->stride_base`；在 `stride_enqueue()` 中，若重新入队的是刚运行完的 `current`，则按最新优先级以 `rq->stride_base + stride_step(proc)` 重算本轮步长。修复后 `priority.c` 比例提升至 `1 2 3 4 4`。

2. **Bug 2：短统计窗口下尾项仍存在 `1 2 3 4 4` 的离散误差**
   - **定位**：`priority.c` 统计窗口约 2000 ms（200 tick）。若沿用 RR 的 `MAX_TIME_SLICE = 5` tick（50 ms），整个窗口仅约 40 个完整时间片，由权重 `1:2:3:4:5`（共 15 份）分摊时，颗粒度过大导致最高权重子进程四舍五入后落为 `4`。
   - **解决**：在 `stride_init()` 中将 Stride 策略独有的 `rq->max_time_slice` 调整为 `1` tick（不修改全局 `MAX_TIME_SLICE` 与 RR 策略）。实测 `priority.c` 稳定输出 `1 2 3 4 5`。代价是调度切换频率相应提高。

3. **Bug 3：长时睡眠进程唤醒后的步进值回绕风险**
   - **定位**：若进程长期睡眠，期间活跃进程的 `lab6_stride` 可能已推进并回绕超过半个 32 位空间；醒来时若直接沿用旧值入堆，将破坏 `proc_stride_comp_f` 的有符号差值比较前提（CFS 中也会出现睡眠进程长期饿死活跃进程的问题）。
   - **解决**：在 `struct sched_class` 中增加可选的 `waking` 回调，在 `wakeup_proc()` 入队前对非 `idleproc` 进程调用。`stride_waking()` 将步进值对齐到 `rq->stride_base`，`cfs_waking()` 将过低的虚拟运行时间提升至 `rq->cfs_min_vruntime`。

---

## 4 测试与实测结果

测试环境：WSL2，RISC-V GCC 10.2.0，QEMU 4.1.1，单 hart，时钟中断周期约 10 ms（1 tick）。

### 4.1 评分与专项测试

原版评分工具与当前仓库评分工具下 `make grade` 均得 **60/60**（RR 10 分、Stride 10 分、`priority` 输出 30 分、启动检查 10 分；CFS 不单独计分）。

在 `stride_sched_class` 与 `cfs_sched_class` 两种启动策略下，注入 `sched_init()` 的 C 专项测试均通过，串口原文一致：

```text
[Test Stride wrap and priority bounds] PASS
CFS weights 1:1, CPU ticks 60:60
CFS weights 1:2, CPU ticks 40:80
[Test CFS shares and wakeup] PASS
```

专项测试覆盖与边界（[tools/test_lab6.c](../code/tools/test_lab6.c#L223-L336)）：

- **`test_lab6_stride_edges()`**：覆盖空堆返回 `NULL`、`0xfffffffeU` 与 `2` 的回绕比较顺序、零权重按 `1` 处理、极大权重 `0xffffffffU` 步长下限为 `1`、超上限时间片重置、`proc_tick` 耗尽置位 `need_resched`、出队清理 `rq`/`proc_num` 以及 `waking` 基准对齐。
- **`test_lab6_cfs_scheduler()`**：使用模拟 PCB 直接调用 `cfs_sched_class` 回调运行 120 tick，验证权重 `1:1` 获 `60:60` tick、`1:2` 获 `40:80` tick；模拟 `sleeper` 离队、`active` 独占 20 tick 后唤醒，验证 `sleeper.cfs_vruntime` 追平基准并在下一 tick 后重新被选中。该用例未测量真实用户进程的睡眠延迟，也未单独覆盖唤醒时直接触发 `CFS_UNIT` 抢占阈值的分支。

### 4.2 QEMU 实测 `user/priority.c`

| 启动日志中的调度类 | 权重 1 (`acc`) | 权重 2 (`acc`) | 权重 3 (`acc`) | 权重 4 (`acc`) | 权重 5 (`acc`) | `sched result` |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `stride_scheduler` | 308000 | 588000 | 868000 | 1140000 | 1428000 | `1 2 3 4 5` |
| `CFS_scheduler` | 308000 | 580000 | 848000 | 1136000 | 1432000 | `1 2 3 4 5` |

注：`acc` 为约 2010 ms 固定窗口内完成的用户态循环工作量，量纲不同于内核 tick 数。额外回归中，`badsegment.c` 与 `divzero.c` 会触发用户态 panic，未列入 Lab6 评分。

### 4.3 六策略公共负载对照

使用 [tools/sched_bench.py](../code/tools/sched_bench.py) 在同一批次 18 次独立构建运行中测得（单 hart、10 ms 粒度、每负载 4 个子进程、每组合 1 次），每格依次为 **平均等待 / 平均响应 / 平均周转（ms）/ 窗口内实际切换次数**：

| 策略 | `equal` 等量 | `mixed` 长短混合 | `weighted` 权重 1、2、4、8 |
| --- | --- | --- | --- |
| RR (`default`) | 205.0 / 80.0 / 290.0 / 9 | 95.0 / 55.0 / 165.0 / 11 | 205.0 / 80.0 / 290.0 / 9 |
| FIFO | 127.5 / 127.5 / 210.0 / 5 | 142.5 / 142.5 / 212.5 / 5 | 127.5 / 127.5 / 210.0 / 5 |
| SJF | 27.5 / 27.5 / 112.5 / 7 | 42.5 / 42.5 / 110.0 / 7 | 27.5 / 27.5 / 107.5 / 7 |
| 固定优先级 | 207.5 / 80.0 / 290.0 / 12 | 95.0 / 55.0 / 165.0 / 11 | 165.0 / 102.5 / 252.5 / 9 |
| **Stride** | **242.5 / 10.0 / 327.5 / 43** | **75.0 / 10.0 / 147.5 / 29** | **172.5 / 10.0 / 255.0 / 33** |
| **CFS** | **237.5 / 10.0 / 322.5 / 41** | **82.5 / 10.0 / 152.5 / 28** | **177.5 / 10.0 / 262.5 / 34** |

- **响应与切换权衡**：Stride（1 tick 时间片）与 CFS（每 tick 推进 `vruntime` 并与队首比较）在三种负载下的平均响应均为 **10.0 ms**，显著低于 RR（55–80 ms）；同时切换次数升至 28–43 次（RR 为 9–11 次），在 `equal` 负载下平均周转时间略高于 RR。
- **权重区分**：在 `weighted` 负载（权重 1、2、4、8）下，Stride 四个子进程周转时间依次为 `340 / 310 / 220 / 150 ms`，CFS 为 `350 / 310 / 230 / 160 ms`，高权重进程均明显提前完成。
- **口径说明**：以上为单轮样本且计时粒度为 10 ms。SJF 使用预设 burst hint，且其入队未补充时间片导致初值为零时每 tick 触发重调度。

### 4.4 复现命令

```bash
set -e
export PATH=/opt/riscv/bin:$PATH
cd /home/crispy/os_homework
work=$(mktemp -d)
cp -a code "$work/src"
cd "$work/src"
make grade GRADE_TMP="$work/grade"
python3 tools/inject.py .
for policy in stride cfs; do
    make clean
    DEFS="-DSCHED_POLICY=${policy}_sched_class" sh tools/grade.sh > "$work/$policy.grade" 2>&1
    cp .qemu.out "$work/$policy.serial"
    grep -E 'sched class|Test |CFS weights|child pid|sched result' "$work/$policy.serial"
done
```

公共压测复现：

```bash
export PATH=/opt/riscv/bin:$PATH
cd /home/crispy/os_homework/code
logs=$(mktemp -d)
for policy in default fifo sjf priority stride cfs; do
    for load in equal mixed weighted; do
        python3 tools/sched_bench.py run --policy "${policy}_sched_class" \
            --workload "$load" --log "$logs/$policy-$load.serial"
    done
done
```

---

## 5 知识点总结与 OS 原理对照

### 5.1 本实验知识点与 OS 原理的对应关系

| 实验知识点 | 对应 OS 原理知识点 | 含义、关系与差异 |
| --- | --- | --- |
| `struct sched_class` 与可选 `waking` 回调 | 调度机制与策略分离 | 原理强调通用调度框架与可插拔策略解耦；实验增加 `waking` 钩子以区分首次唤醒/睡眠恢复与普通时间片轮转重新入队。 |
| Stride 步长与斜堆优先队列 | 比例份额调度（Proportional-Share） | 原理用确定性步进值与步长实现按权重分配 CPU；实验用斜堆实现均摊 $O(\log n)$ 维护，并通过 `stride_base` 与 `stride_enqueue` 重算修正首次运行后改权重的时序差异。 |
| `BIG_STRIDE = 0x7FFFFFFFU` 与有符号差值 | 有限字长计数器回绕（Wrap-around） | 原理模型中步进值无限增长；内核受 32 位无符号整型限制，依靠极差不变量和模运算保持全序，并借助唤醒对齐维持前提。 |
| `cfs_vruntime` 与 `cfs_min_vruntime` | 完全公平调度（CFS） | 原理按权重折算虚拟运行时间并抑制睡眠任务唤醒后的过度抢占；实验用 64 位定点数和升序双向链表保留了核心公平与补偿语义，简化了底层树结构与动态权重表。 |
| Stride 1 tick vs RR 5 tick | 响应时间与切换开销权衡 | 原理指出更小时间片带来更细粒度的比例分配和更短响应时间，但增加上下文切换开销；实测数据印证了这一取舍。 |

### 5.2 OS 原理中重要但本实验未覆盖的知识点

- **多核 SMP 调度与负载均衡**：本实验仅在单 hart 上运行，使用全局运行队列与本地关中断；未涉及每核运行队列（per-CPU rq）、队列自旋锁与锁顺序、跨核 IPI 抢占、负载均衡及 CPU/NUMA 亲和性。
- **实时调度与优先级反转治理**：未涵盖 EDF / Rate-Monotonic 等实时调度算法，也未涉及优先级继承或优先级天花板协议。
- **I/O 密集型负载与多级反馈队列（MLFQ）**：基准测试均为纯 CPU 密集型循环，未评估阻塞/交互混合场景及动态调整优先级的 MLFQ。
- **层级化资源隔离**：未涉及 cgroup / group scheduling 级别的组间带宽配额与公平份额管理。
