#include <riscv.h>

//lab4 请补充你在lab4中的代码
//LAB4 function3 2411276-林靖然
/*
 * 保存旧线程的 context，再加载新线程的 context。
 * a0 指向 from，a1 指向 to。s0-s11 按函数调用约定保存，
 * ra 和 sp 分别记录继续位置及栈位置。偏移与 proc.h 的字段布局一致。
 */
.text
.globl switch_to
switch_to:
    // 把 CPU 上的寄存器保存进旧线程的 context。
    sd ra,   0(a0)
    sd sp,   8(a0)
    sd s0,  16(a0)
    sd s1,  24(a0)
    sd s2,  32(a0)
    sd s3,  40(a0)
    sd s4,  48(a0)
    sd s5,  56(a0)
    sd s6,  64(a0)
    sd s7,  72(a0)
    sd s8,  80(a0)
    sd s9,  88(a0)
    sd s10, 96(a0)
    sd s11, 104(a0)

    // 换用新线程的返回地址、栈指针和其余保存下来的寄存器。
    ld ra,   0(a1)
    ld sp,   8(a1)
    ld s0,  16(a1)
    ld s1,  24(a1)
    ld s2,  32(a1)
    ld s3,  40(a1)
    ld s4,  48(a1)
    ld s5,  56(a1)
    ld s6,  64(a1)
    ld s7,  72(a1)
    ld s8,  80(a1)
    ld s9,  88(a1)
    ld s10, 96(a1)
    ld s11, 104(a1)

    // ret 使用刚恢复的 ra。新线程的 ra 由 B 预先设为 forkret。
    ret
