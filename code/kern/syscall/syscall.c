#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <vmm.h>
#include <error.h>
#include <clock.h>

//lab5 请补充你在lab5中的代码
static bool syscall_buffer_valid(uintptr_t addr, size_t len, bool write)
{
    struct mm_struct *mm = current->mm;
    if (mm == NULL || !user_mem_check(mm, addr, len, write))
    {
        return 0;
    }

    // A VMA can contain pages that have not been mapped, including stack gaps.
    pte_t perm = PTE_V | PTE_U | (write ? PTE_W : PTE_R);
    for (uintptr_t va = ROUNDDOWN(addr, PGSIZE); va < addr + len; va += PGSIZE)
    {
        pte_t *ptep = get_pte(mm->pgdir, va, 0);
        if (ptep == NULL || (*ptep & perm) != perm)
        {
            return 0;
        }
    }
    return 1;
}

static int sys_exit(uint64_t arg[])
{
    return do_exit((int)arg[0]);
}

static int sys_fork(uint64_t arg[])
{
    struct trapframe *tf = current->tf;
    return do_fork(0, tf->gpr.sp, tf);
}

static int sys_wait(uint64_t arg[])
{
    int *code_store = (int *)arg[1];
    if (code_store != NULL && !syscall_buffer_valid(arg[1], sizeof(*code_store), 1))
    {
        return -E_INVAL;
    }
    return do_wait((int)arg[0], code_store);
}

static int sys_exec(uint64_t arg[])
{
    const char *name = (const char *)arg[0];
    size_t len = arg[1];
    unsigned char *binary = (unsigned char *)arg[2];
    size_t size = arg[3];
    if (!syscall_buffer_valid(arg[0], len, 0) ||
        !syscall_buffer_valid(arg[2], size, 0))
    {
        return -E_INVAL;
    }
    // The loader must consume user buffers before releasing the old address space.
    return do_execve(name, len, binary, size);
}

static int sys_yield(uint64_t arg[])
{
    return do_yield();
}

static int sys_kill(uint64_t arg[])
{
    return do_kill((int)arg[0]);
}

static int sys_getpid(uint64_t arg[])
{
    return current->pid;
}

static int sys_putc(uint64_t arg[])
{
    cputchar((int)arg[0]);
    return 0;
}

static int sys_pgdir(uint64_t arg[])
{
    print_pgdir();
    return 0;
}


static int sys_gettime(uint64_t arg[])
{
    return (int)(ticks * 10);
}

static int sys_lab6_set_priority(uint64_t arg[])
{
    lab6_set_priority((uint32_t)arg[0]);
    return 0;
}

static int sys_lab6_set_burst_hint(uint64_t arg[])
{
    lab6_set_burst_hint((uint32_t)arg[0]);
    return 0;
}

static int (*const syscalls[])(uint64_t arg[]) = {
    [SYS_exit] = sys_exit,
    [SYS_fork] = sys_fork,
    [SYS_wait] = sys_wait,
    [SYS_exec] = sys_exec,
    [SYS_yield] = sys_yield,
    [SYS_kill] = sys_kill,
    [SYS_getpid] = sys_getpid,
    [SYS_putc] = sys_putc,
    [SYS_pgdir] = sys_pgdir,
    [SYS_gettime] = sys_gettime,
    [SYS_lab6_set_priority] = sys_lab6_set_priority,
    [SYS_lab6_set_burst_hint] = sys_lab6_set_burst_hint,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

void syscall(void)
{
    struct trapframe *tf = current->tf;
    uintptr_t num = tf->gpr.a0;
    if (num >= NUM_SYSCALLS || syscalls[num] == NULL)
    {
        tf->gpr.a0 = -E_INVAL;
        return;
    }

    uint64_t arg[] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
    tf->gpr.a0 = syscalls[num](arg);
}
