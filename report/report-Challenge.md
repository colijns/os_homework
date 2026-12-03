## Lab5 扩展练习

A 部分报告中的物理页直接复制和双 GDB 记录对应云端基础版本 `f9c6bdf`。本节记录该版本之后的写时复制实现及验证。

### 1. 写时复制

#### 1.1 规格与实现

普通 `fork()` 为子进程建立独立的 VMA 和页表。原本可写的页在父子页表中指向同一物理页，两个叶 PTE 都清除 `PTE_W` 并设置软件位 `PTE_COW`。原本只读的页也能共享，写入请求按原有权限规则处理。

`copy_mm()` 持有父地址空间的锁。`dup_mmap()` 先登记子 VMA，再用 `copy_range()` 的共享分支安装子映射。子进程发布前，父子映射一起写保护。

```c
int ret = copy_range(to->pgdir, from->pgdir, src->vm_start, src->vm_end, 1);
// [笔记] 父页与子页的 PTE 现在引用同一物理页，page_insert 增加该页的引用计数。
```

子页表全部建好后，`write_protect_shared_range()` 修改叶 PTE，随后 `flush_tlb()` 清除父进程可能缓存的可写地址转换。构建阶段若分配失败，调用方用 `exit_mmap()` 释放已装入的子映射，父页表仍处于提交前的状态。 [dup_mmap](../code/kern/mm/vmm.c#L232) · [copy_range](../code/kern/mm/pmm.c#L340)

用户态写 COW 页会触发 `CAUSE_STORE_PAGE_FAULT`。`do_cow_fault()` 在地址空间锁内用 `stval` 查验 VMA 和当前叶 PTE，然后更新映射。成功后保持陷入帧的 `epc`，返回用户态时重试原存储指令。

```c
if (tf->cause == CAUSE_STORE_PAGE_FAULT && current != NULL &&
    !trap_in_kernel(tf) && do_cow_fault(current->mm, tf->tval) == 0)
{
    return; // [笔记] epc 仍指向触发缺页的 store。
}
```

`waitpid()` 的退出码由内核写入用户缓冲区。`user_buffer_check()` 识别可写 VMA 中的 COW 页，`copy_to_user()` 在实际 `memcpy()` 前准备缓冲区覆盖的全部页面，从而保证回写只影响调用进程。 [写缺页入口](../code/kern/trap/trap.c#L127) · [写回用户缓冲区](../code/kern/mm/vmm.c#L350)

#### 1.2 页状态转换

| 当前状态 | 事件 | 映射与引用计数的变化 |
| --- | --- | --- |
| 私有可写页 | `fork()` 成功 | 父子 PTE 指向原物理页，清 `PTE_W`、置 `PTE_COW`，引用计数加一。 |
| COW 页 | 再次 `fork()` 成功 | 子 PTE 继承 COW 标记，引用计数加一。 |
| COW 页且引用数大于 1 | 用户存储或内核写回 | 复制整页，写入方映射新页并恢复写权限，原页引用计数减一。 |
| COW 页且引用数等于 1 | 用户存储或内核写回 | 原页恢复写权限并清除 COW 标记。 |
| 原本只读的页 | `fork()` 或尝试写入 | `fork()` 共享只读映射。尝试写入按权限错误处理。 |
| COW 页且需要分配新页 | 分配失败 | 返回错误，原 PTE、页内容和引用计数保持一致。 |
| 任意已映射页 | 退出或解除映射 | 清除本进程的映射。引用计数减至零时释放物理页。 |

实现提示围绕两个提交时点展开。子页表准备成功后才降低父页的权限，写入方成功取得目标页后才替换原映射。接入时发现原系统调用的写缓冲区检查只接受 `PTE_W`，因此在 VMA 允许写的前提下识别 `PTE_COW`，并在真正写入前完成页分离。

#### 1.3 Dirty COW 的竞态与修复

Linux 的 `get_user_pages()` 在处理写入请求时，旧实现可能在完成一次 COW 后清除 `FOLL_WRITE`。如果页表映射在随后取页前发生变化，早先针对旧映射作出的判断就会失效，写请求可能得到原文件映射所用的页。修复保留 `FOLL_WRITE`，用 `FOLL_COW` 记录复制状态，并在跟随当前页表项时结合其可写位或脏位重新验证该状态。 [Linux 修复提交](https://github.com/torvalds/linux/commit/19be0eaffa3ac7d8eb6784ad9bdbc7d67ed8e619)

本实验在 QEMU 单 hart 下运行。对同一地址空间，检查 VMA、重新读取 PTE 和安装目标页都在其锁内完成，页引用计数随映射的增加或删除更新。修改映射或权限后执行 `sfence.vma`，让后续访问重新查页表。

#### 1.4 测试与实测结果

- 内核用例比较父子物理页和 PTE 标志，检查多次 `fork()`、真正只读页、稀疏映射、分配失败回滚、共享页写入分离、单引用原地恢复和最终空闲页数。 [内核用例](../code/kern/mm/cow_test.c#L70)
- 用户用例让父子修改不同数据页，并保留一个仍映射旧状态页的子进程。父进程通过 `waitpid()` 写入另一个子进程的退出码，观察者仍应读到原值。 [用户用例](../code/user/cowtest.c#L12)

在配置 `GCCPREFIX` 和 `QEMU` 的干净实验副本中，从 `code` 目录运行以下命令。

```bash
DEFS=-DLAB5_COW_TEST make -j8 build-cowtest
make qemu
```

| 验证环境 | 实测结果 |
| --- | --- |
| GCC 15.1.0 + QEMU 7.0.0 | `check_cow() succeeded!`、`cowtest pass.`、`init check memory pass.` |
| GCC 10.2.0 + QEMU 4.1.1 | `check_cow() succeeded!`、`cowtest pass.`、`init check memory pass.` |
| 教师 `make grade`，GCC 10.2.0 + QEMU 4.1.1 | 13 项全部通过，`Total Score: 130/130` |

### 2. 用户程序何时进入内存

**构建与启动**　以 `exit` 为例，用户程序先单独链接成 ELF。内核链接命令用 `--format=binary` 把该 ELF 作为字节数据嵌入 `kernel`，`objcopy` 生成的 `ucore.img` 继续包含这些字节。QEMU 加载 `ucore.img` 时，用户 ELF 随内核镜像进入来宾物理内存。 [构建与镜像规则](../code/Makefile#L170)

**运行时装载**　`user_main()` 通过链接器生成的起始地址和长度选出对应的 ELF。`kernel_execve()` 调用 `do_execve()`，由 `load_icode()` 按 `PT_LOAD` 建立用户映射、装入段内容、准备用户栈并设置 `tf->epc = elf->e_entry`。随后执行 `sret`，处理器从用户入口 `_start` 开始取指。 [选择 ELF](../code/kern/process/proc.c#L840) · [装入 ELF 段](../code/kern/process/proc.c#L385)

**与常见操作系统的差别**　Linux 的 `execve()` 在运行时打开指定的可执行文件，并以文件为后备建立 ELF 段映射，页面可以在访问时调入。Lab5 从内核镜像中的 ELF 字节构造进程地址空间并直接装入段页。内嵌方式让实验能够直接演示用户页表、进程映像和第一次进入用户态。 [Linux ELF 文件映射](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c#L334)
