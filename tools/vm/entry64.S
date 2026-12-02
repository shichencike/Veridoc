/* entry64.S - 64 位入口（as --64）
 *
 * 由 32 位加载器 lgdt + ljmp $0x08 跳进来，此时已在长模式。
 * 载入数据段、设置栈，进入 64.c 的 start64()。
 */
    .section .text.start64_entry,"ax"
    .code64
    .global start64_entry
    .type start64_entry, @function
start64_entry:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movq $0x220000, %rsp   /* 固定栈顶，避开 .bss 尾部边界 */
    call start64
1:  hlt
    jmp 1b

    .section .stack,"aw",@nobits
    .align 16
stack64:  .skip 65536
    .global stack_top64
stack_top64:
