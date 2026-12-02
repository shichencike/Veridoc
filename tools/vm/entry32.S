/* entry32.S - SeaBIOS 交接入口：Multiboot 头 + 切到 C
 *
 * SeaBIOS 的 Multiboot 装载器只接受 32 位 ELF，因此整个工具链都是
 * `as --32` / `gcc -m32` / `ld -m elf_i386`。长模式切换放在 64.c 里。
 */
    .section .multiboot, "a"
    .align 4
    .long 0x1BADB002            /* magic */
    .long 0x00000000            /* 只用 ELF 程序头装载：QEMU 对 AOUT_KLUDGE 的校验很挑 */
    .long -(0x1BADB002)

    .section .stack,"aw",@nobits
    .align 16
stack:      .skip 65536
stack_top:

    .section .text
    .code32
    .global _start
    .type _start, @function
_start:
    cli
    movl $stack_top, %esp
    movl %esp, %ebp
    pushl %ebx                  /* Multiboot 信息结构指针 */
    pushl %eax                  /* magic */
    call start32
1:  hlt
    jmp 1b
