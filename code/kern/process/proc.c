#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

extern char bootstack[];

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4: migrate the PCB baseline. New Lab5 fields start clear.
static struct proc_struct *alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
        proc->rq = NULL;
        list_init(&proc->run_link);
        proc->time_slice = 0;
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
    }
    return proc;
}

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, strnlen(name, PROC_NAME_LEN));
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}






// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

//lab5 function2 YOUR CODE update kernel_thread
// Lab4 kernel thread path, used while the first user process is integrated.
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 YOUR CODE update copy_mm
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *oldmm = current->mm;
    if (oldmm == NULL)
    {
        proc->mm = NULL;
        proc->pgdir = boot_pgdir_pa;
        return 0;
    }

    if (clone_flags & CLONE_VM)
    {
        proc->mm = oldmm;
        mm_count_inc(oldmm);
        proc->pgdir = current->pgdir;
        return 0;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }

    int ret = setup_pgdir(mm);
    if (ret != 0)
    {
        mm_destroy(mm);
        return ret;
    }

    lock_mm(oldmm);
    ret = dup_mmap(mm, oldmm);
    unlock_mm(oldmm);
    if (ret != 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    set_mm_count(mm, 1);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

static void copy_thread(struct proc_struct *proc, uintptr_t stack,
                        struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE - sizeof(*tf));
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = stack == 0 ? (uintptr_t)proc->tf : stack;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

static bool
vma_overlaps(struct mm_struct *mm, uintptr_t start, uintptr_t end)
{
    list_entry_t *list = &mm->mmap_list;
    for (list_entry_t *le = list_next(list); le != list; le = list_next(le))
    {
        struct vma_struct *vma = le2vma(le, list_link);
        if (start < vma->vm_end && vma->vm_start < end)
        {
            return 1;
        }
    }
    return 0;
}

static void
discard_mm(struct mm_struct *mm)
{
    exit_mmap(mm);
    put_pgdir(mm);
    mm_destroy(mm);
}

static int
load_icode(unsigned char *binary, size_t size, struct mm_struct **mm_store,
           struct trapframe *tf)
{
    if (size < sizeof(struct elfhdr))
    {
        return -E_INVAL_ELF;
    }

    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC ||
        elf->e_phentsize != sizeof(struct proghdr) ||
        elf->e_phoff > size ||
        elf->e_phnum > (size - elf->e_phoff) / sizeof(struct proghdr))
    {
        return -E_INVAL_ELF;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    int ret = setup_pgdir(mm);
    if (ret != 0)
    {
        mm_destroy(mm);
        return ret;
    }

    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    bool entry_valid = 0;
    for (size_t i = 0; i < elf->e_phnum; i++, ph++)
    {
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0)
        {
            continue;
        }
        if (ph->p_filesz > ph->p_memsz ||
            ph->p_offset > size || ph->p_filesz > size - ph->p_offset ||
            ph->p_va > (uintptr_t)-1 - ph->p_memsz)
        {
            ret = -E_INVAL_ELF;
            goto failed;
        }

        uintptr_t seg_start = ph->p_va;
        uintptr_t seg_end = seg_start + ph->p_memsz;
        uintptr_t map_start = ROUNDDOWN(seg_start, PGSIZE);
        uintptr_t map_end = ROUNDUP(seg_end, PGSIZE);
        if (!USER_ACCESS(map_start, map_end) ||
            vma_overlaps(mm, map_start, map_end))
        {
            ret = -E_INVAL_ELF;
            goto failed;
        }

        uint32_t vm_flags = 0;
        uint32_t perm = PTE_U;
        if (ph->p_flags & ELF_PF_R)
        {
            vm_flags |= VM_READ;
            perm |= PTE_R;
        }
        if (ph->p_flags & ELF_PF_W)
        {
            vm_flags |= VM_WRITE;
            perm |= PTE_R | PTE_W;
        }
        if (ph->p_flags & ELF_PF_X)
        {
            vm_flags |= VM_EXEC;
            perm |= PTE_X;
        }
        if (vm_flags == 0)
        {
            ret = -E_INVAL_ELF;
            goto failed;
        }

        ret = mm_map(mm, seg_start, ph->p_memsz, vm_flags, NULL);
        if (ret != 0)
        {
            goto failed;
        }
        for (uintptr_t va = map_start; va < map_end; va += PGSIZE)
        {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL)
            {
                ret = -E_NO_MEM;
                goto failed;
            }
            memset(page2kva(page), 0, PGSIZE);
        }

        uintptr_t va = seg_start;
        size_t remain = ph->p_filesz;
        unsigned char *src = binary + ph->p_offset;
        while (remain != 0)
        {
            struct Page *page = get_page(mm->pgdir, va, NULL);
            assert(page != NULL);
            size_t offset = PGOFF(va);
            size_t chunk = PGSIZE - offset;
            if (chunk > remain)
            {
                chunk = remain;
            }
            memcpy((unsigned char *)page2kva(page) + offset, src, chunk);
            va += chunk;
            src += chunk;
            remain -= chunk;
        }

        if ((ph->p_flags & ELF_PF_X) &&
            elf->e_entry >= seg_start && elf->e_entry < seg_end)
        {
            entry_valid = 1;
        }
    }

    if (!entry_valid || !USER_ACCESS(elf->e_entry, elf->e_entry + 1))
    {
        ret = -E_INVAL_ELF;
        goto failed;
    }

    uintptr_t stack_start = USTACKTOP - USTACKSIZE;
    if (vma_overlaps(mm, stack_start, USTACKTOP))
    {
        ret = -E_INVAL_ELF;
        goto failed;
    }
    ret = mm_map(mm, stack_start, USTACKSIZE,
                 VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0)
    {
        goto failed;
    }
    for (uintptr_t va = stack_start; va < USTACKTOP; va += PGSIZE)
    {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va,
                                             PTE_U | PTE_R | PTE_W);
        if (page == NULL)
        {
            ret = -E_NO_MEM;
            goto failed;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    memset(tf, 0, sizeof(*tf));
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE) &
                 ~(SSTATUS_SPP | SSTATUS_SIE);
    tf->epc = elf->e_entry;
    tf->gpr.sp = USTACKTOP;
    *mm_store = mm;
    return 0;

failed:
    discard_mm(mm);
    return ret;
}

//lab5 function2 YOUR CODE
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    if (name == NULL || binary == NULL || size == 0)
    {
        return -E_INVAL;
    }

    char proc_name[PROC_NAME_LEN + 1];
    memset(proc_name, 0, sizeof(proc_name));
    size_t name_len = len == 0 ? strnlen(name, PROC_NAME_LEN) :
                      (len < PROC_NAME_LEN ? len : PROC_NAME_LEN);
    if (len != 0 && current->mm != NULL)
    {
        if (!copy_from_user(current->mm, proc_name, name, name_len, 0))
        {
            return -E_INVAL;
        }
    }
    else
    {
        memcpy(proc_name, name, name_len);
    }

    unsigned char *image = kmalloc(size);
    if (image == NULL)
    {
        return -E_NO_MEM;
    }
    if (len != 0 && current->mm != NULL)
    {
        if (!copy_from_user(current->mm, image, binary, size, 0))
        {
            kfree(image);
            return -E_INVAL;
        }
    }
    else
    {
        memcpy(image, binary, size);
    }

    struct mm_struct *newmm = NULL;
    struct trapframe newtf;
    int ret = load_icode(image, size, &newmm, &newtf);
    kfree(image);
    if (ret != 0)
    {
        return ret;
    }

    if (current->tf == NULL)
    {
        discard_mm(newmm);
        return -E_INVAL;
    }

    set_mm_count(newmm, 1);
    struct mm_struct *oldmm = current->mm;
    current->mm = newmm;
    current->pgdir = PADDR(newmm->pgdir);
    *current->tf = newtf;
    set_proc_name(current, proc_name);
    lsatp(current->pgdir);
    flush_tlb();

    if (oldmm != NULL && mm_count_dec(oldmm) == 0)
    {
        discard_mm(oldmm);
    }
    return 0;
}

//lab5 function3 YOUR CODE
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (nr_process >= MAX_PROCESS)
    {
        return -E_NO_FREE_PROC;
    }
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
    {
        return -E_NO_MEM;
    }
    proc->parent = current;
    set_proc_name(proc, current->name);
    proc->sched_burst_hint = current->sched_burst_hint;
    proc->sched_estimated_burst = current->sched_burst_hint;

    int ret = setup_kstack(proc);
    if (ret != 0)
    {
        goto free_proc;
    }
    ret = copy_mm(clone_flags, proc);
    if (ret != 0)
    {
        goto free_stack;
    }

    copy_thread(proc, stack, tf);
    bool intr_flag;
    local_intr_save(intr_flag);
    proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    local_intr_restore(intr_flag);

    wakeup_proc(proc);
    return proc->pid;

free_stack:
    put_kstack(proc);
free_proc:
    kfree(proc);
    return ret;
}

//lab5 function4 YOUR CODE
int do_exit(int error_code)
{
    // 2411276 林靖然
    if (current == idleproc || current == initproc)
    {
        panic("idleproc or initproc attempted to exit");
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    struct proc_struct *proc = current;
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
    struct proc_struct *parent = proc->parent;
    if (parent->state == PROC_SLEEPING && parent->wait_state == WT_CHILD)
    {
        wakeup_proc(parent);
    }

    // 将子进程挂到 init 的子进程链表，进程总数不变。
    while (proc->cptr != NULL)
    {
        struct proc_struct *child = proc->cptr;
        proc->cptr = child->optr;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL)
        {
            child->optr->yptr = child;
        }
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->state == PROC_SLEEPING &&
            initproc->wait_state == WT_CHILD)
        {
            wakeup_proc(initproc);
        }
    }
    local_intr_restore(intr_flag);

    schedule();
    panic("a zombie process was scheduled");
}

int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

int do_kill(int pid)
{
    bool intr_flag;
    local_intr_save(intr_flag);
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
    local_intr_restore(intr_flag);
    return ret;
}

//lab5 function2 YOUR CODE update do_wait
int do_wait(int pid, int *code_store)
{
    // 2411276 林靖然
    bool intr_flag;
    local_intr_save(intr_flag);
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
        if (child == NULL)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }

        // wait(0) 跳过尚未退出的子进程，查找可回收的僵尸进程。
        while (pid == 0 && child != NULL && child->state != PROC_ZOMBIE)
        {
            child = child->optr;
        }
        if (child != NULL && child->state == PROC_ZOMBIE)
        {
            if (code_store != NULL &&
                !copy_to_user(current->mm, code_store, &child->exit_code, sizeof(*code_store)))
            {
                local_intr_restore(intr_flag);
                return -E_INVAL;
            }
            unhash_proc(child);
            remove_links(child);
            local_intr_restore(intr_flag);
            put_kstack(child);
            kfree(child);
            return 0;
        }

        // 从检查子进程到进入睡眠持续关中断，避免错过唤醒。
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
    }
}

static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, 0, binary, size);
    if (ret != 0)
    {
        return ret;
    }

    struct trapframe *tf = current->tf;
    tf->gpr.a0 = 0;
    tf->gpr.a1 = 0;
    forkrets(tf);
    panic("kernel_execve: trap return unexpectedly returned");
}

#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(hello);
#endif
    panic("failed to execute the user program");
}

static int init_main(void *arg)
{
    cprintf("this initproc, pid = %d, name = \"%s\"\n", current->pid, get_proc_name(current));
    cprintf("To U: \"%s\".\n", (const char *)arg);

    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
    {
        panic("cannot start user_main: %e", pid);
    }

    // 逐个等待并回收退出的用户进程，直到 init 不再有子进程。
    while (do_wait(0, NULL) == 0)
    {
        schedule();
    }

    cprintf("all user-mode processes have quit.\n");
    cprintf("init check memory pass.\n");
    panic("initproc exit.\n");
}

//lab4: initialize the bootstrap thread and start the first kernel thread.
void proc_init(void)
{
    list_init(&proc_list);
    for (size_t i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(&hash_list[i]);
    }

    idleproc = alloc_proc();
    if (idleproc == NULL)
    {
        panic("cannot alloc idleproc");
    }

    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;

    int pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("cannot start init_main: %e", pid);
    }
    initproc = find_proc(pid);
    assert(initproc != NULL && initproc->pid == 1);
    set_proc_name(initproc, "init");
}

void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        lsatp(proc->pgdir);
        flush_tlb();
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

void cpu_idle(void)
{
    for (;;)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    current->lab6_priority = priority == 0 ? 1 : priority;
}

void lab6_set_burst_hint(uint32_t ticks)
{
    current->sched_burst_hint = ticks;
    current->sched_estimated_burst = ticks;
}
