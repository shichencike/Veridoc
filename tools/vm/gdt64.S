/* gdt64.S - 长模式用的 GDT
 *
 * 只放数据。64 位入口在 64_entry.S 里：.code64 的代码块放进独立目标文件
 * （由 as --64 生成），最后用 ld -m elf_i386 把两者拼在一起——ld 允许
 * 混合输入，输出的 ELF32 头让 SeaBIOS 愿意装载。
 *
 * gdt64_desc 在 32 位阶段被 lgdt 读取。
 */
    .section .data
    .align 8
    .global gdt64
gdt64:
    .quad 0
    .quad 0x00AF9A000000FFFF    /* 代码段：64 位，DPL0，4G 上限 */
    .quad 0x00CF92000000FFFF    /* 数据段 */
    .global gdt64_desc
gdt64_desc:
    .word 23                    /* 3 项 x 8 - 1 */
    .long gdt64
