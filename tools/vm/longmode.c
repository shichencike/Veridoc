/* longmode.c - 32→64 位切换（被 32 位加载器调用）
 *
 * 只做三件事：建恒等页表、打开 PAE + 长模式 + 分页、远跳转进 64.c 的
 * start64()。参数（Multiboot magic / 信息指针）通过固定的内存槽传递，
 * 避免写 64 位间接跳转的内联汇编（32 位 as 表示不了）。
 */
typedef unsigned int   u32;
typedef unsigned long long u64;

static u64 pml4[512] __attribute__((aligned(4096)));
static u64 pdpt[512] __attribute__((aligned(4096)));
static u64 pd[512 * 4] __attribute__((aligned(4096)));

/* 与 64 位一侧共享的固定物理地址槽（64 位部分不参与这次链接，
   只能靠固定地址通信）：
     0x220000  magic
     0x220004  mbi
     0x220008  PE 映像基址
     0x220010  PE ImageBase
     0x220020  导出符号名数组地址
     0x220024  导出符号函数指针数组地址
     0x220028  导出符号个数 */
#define BOOT_SLOT 0x00220000u
#define SLOT_W(i) (*(volatile u32 *)(unsigned long)(BOOT_SLOT + (i) * 4))

#include "k64_blob.h"

void __attribute__((noreturn)) start64_entry(void);

void __attribute__((noreturn)) enter_long_mode(u32 magic, u32 mbi)
{
    SLOT_W(0) = magic;
    SLOT_W(1) = mbi;

    /* 先把 64 位部分搬到它的链接地址（0x200000）。
       为什么不用 ELF 段直接摆：-kernel 只会装载 ELF 里"文件存在"的段，
       而 objcopy 把 64 位 ELF 转 32 位时会丢掉 x86-64 重定位，
       所以改用「64 位先独立链接 → 取原始字节 → 这里拷到固定地址」。 */
    {
        unsigned char *dst = (unsigned char *)(unsigned long)K64_BLOB_ADDR;
        for (u32 i = 0; i < K64_BLOB_SIZE; ++i) dst[i] = k64_blob[i];
    }

    for (int i = 0; i < 512 * 4; ++i)
        pd[i] = ((u64)i << 21) | 0x83;      /* present | rw | PS */

    pdpt[0] = (u64)(u32)(unsigned long)pd | 0x3;
    pml4[0] = (u64)(u32)(unsigned long)pdpt | 0x3;

    u32 cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= 0x20;                             /* PAE */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));

    __asm__ volatile("mov %0, %%cr3" : : "r"((u32)(unsigned long)pml4));

    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    lo |= 0x100;                             /* LME */
    __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(0xC0000080u));

    u32 cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;                      /* PG */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));

    __asm__ volatile("lgdt gdt64_desc");
    /* 64 位代码不在同一个链接单元里，只能跳到它的绝对地址。
       用变量而不是立即数：GCC 的 "i" 约束会把 $0x200000 变成符号名。 */
    {
        /* 64 位远指针：6 字节 = 4 字节偏移 + 2 字节选择子 */
        struct { unsigned int off; unsigned short sel; } __attribute__((packed)) fp;
        fp.off = K64_BLOB_ADDR;
        fp.sel = 0x08;
        __asm__ volatile("ljmpl *%0" : : "m"(fp));
    }

    for (;;) { }
}

/* 把 PE 预装载的结果写进槽，供 64 位一侧读取 */
void publish_pe(u32 img, u32 base, u32 names, u32 funcs, u32 count)
{
    SLOT_W(2) = img;
    SLOT_W(4) = base;
    SLOT_W(8) = names;
    SLOT_W(9) = funcs;
    SLOT_W(10) = count;
}
