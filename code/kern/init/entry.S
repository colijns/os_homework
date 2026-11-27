#include <mmu.h>
#include <memlayout.h>
#include <riscv.h>

    .set boot_identity_slot, DRAM_BASE >> PDX1SHIFT
    .set boot_dram_pte, ((DRAM_BASE >> PGSHIFT) << PTE_PPN_SHIFT) | 0xcf

    .section .text,"ax",%progbits
    .globl kern_entry
kern_entry:
    # a0: hartid
    # a1: dtb physical address
    # save hartid and dtb address
    la t0, boot_hartid
    sd a0, 0(t0)
    la t0, boot_dtb
    sd a1, 0(t0)
    # t0 := 三级页表的虚拟地址
    lui     t0, %hi(boot_page_table_sv39)
    # t1 := 0xffffffff40000000 即虚实映射偏移量
    li      t1, 0xffffffffc0000000 - 0x80000000
    # t0 减去虚实映射偏移量 0xffffffff40000000，变为三级页表的物理地址
    sub     t0, t0, t1
    # t0 >>= 12，变为三级页表的物理页号
    srli    t0, t0, 12

    # t1 := 8 << 60，设置 satp 的 MODE 字段为 Sv39
    li      t1, 8 << 60
    # 将刚才计算出的预设三级页表物理页号附加到 satp 中
    or      t0, t0, t1
    # 将算出的 t0(即新的MODE|页表基址物理页号) 覆盖到 satp 中
    csrw    satp, t0
    # 使用 sfence.vma 指令刷新 TLB
    sfence.vma

    # The identity mapping keeps instruction fetches valid until this jump.
    lui sp, %hi(bootstacktop)
    lui t0, %hi(.Lkernel_mapped)
    addi t0, t0, %lo(.Lkernel_mapped)
    jr t0

.Lkernel_mapped:
    # Keep only the high mapping before creating process page tables.
    la t0, boot_page_table_sv39
    sd zero, boot_identity_slot * REGBYTES(t0)
    sfence.vma
    tail kern_init

.section .data
    # .align 2^12
    .align PGSHIFT
    .global bootstack
bootstack:
    .space KSTACKSIZE
    .global bootstacktop
bootstacktop:

.section .data
    # 由于我们要把这个页表放到一个页里面，因此必须 12 位对齐
    .align PGSHIFT
    .global boot_page_table_sv39
# Use 1 GiB leaves for the boot identity and high kernel mappings.
boot_page_table_sv39:
    .zero REGBYTES * boot_identity_slot
    .quad boot_dram_pte
    .zero REGBYTES * (NPDEENTRY - boot_identity_slot - 2)
    .quad boot_dram_pte
    .global boot_hartid
boot_hartid:
    .quad 0
    .global boot_dtb
boot_dtb:
    .quad 0
