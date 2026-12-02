/* link.ld - 最终镜像的 32 位链接
 *
 * SeaBIOS 的 Multiboot 装载器只认 1MB 以上的物理地址。
 *
 * 这里刻意**不**和链接器的默认文件偏移较劲：ld 会把节的文件偏移
 * 压到比 VMA 小 1MB 的位置再加一点，导致 QEMU 按偏移装载后数据错位，
 * 代码读到的字面量全是 0。与其写一堆 AT() 去斗，不如让 start32() 在
 * 入口处自己把镜像整体搬到正确的 VMA（见 loader.c 的 relocate_image）。
 * 镜像本来就 < 2MB，搬一次的成本可以忽略。
 */
ENTRY(_start)

SECTIONS
{
    . = 1M;

    .multiboot : { *(.multiboot) }
    .text   : { *(.text) *(.text.*) }
    .rodata : { *(.rodata) *(.rodata.*) }
    .data   : { *(.data) *(.data.*) }

    _img_vma_start = ADDR(.multiboot);
    _img_vma_end   = ADDR(.data) + SIZEOF(.data);

    .bss (NOLOAD) : { *(COMMON) *(.bss) *(.bss.*) }
    .stack (NOLOAD) : { *(.stack) }

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
