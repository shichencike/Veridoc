/* link64.ld - 64 位部分的独立链接（先把重定位全部定死，再转 ELF32）
 *
 * 关键点：objcopy -O elf32-i386 会把 x86-64 的重定位（R_X86_64_32S /
 * R_X86_64_PLT32）整段丢掉，于是全局字符串指针停在 0 附近 —— 表现就是
 * 进了长模式但所有 print("...") 的字面量凭空消失。
 * 所以必须先用 ld -m elf_x86_64 把 64 位目标文件链接成一个可执行段，
 * 让所有重定位在 64 位视角下走完，再交给 32 位的 ld 做最终拼装。
 */
ENTRY(start64_entry)
SECTIONS
{
    /* 衔接 1MB 起点的镜像；栈单独留在低地址，确保被恒等页表覆盖 */
    . = 0x00200000;   /* 64 位部分整体放在 2MB 处，与 32 位镜像互不干扰 */
    .text64 : { *(.text.start64_entry) *(.text*) }   /* 入口必须排在 0x200000 开头 */
    . = ALIGN(16);
    .rodata64 : { *(.rodata*) }
    . = ALIGN(16);
    .data64 : { *(.data*) }
    . = ALIGN(16);
    .stack64 (NOLOAD) : { *(.stack*) }
    .bss64 (NOLOAD) : { *(COMMON) *(.bss*) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.rela*) }
}
