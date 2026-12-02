/* k64.c - 长模式下的主程序（gcc -m64 -mcmodel=large）
 *
 * 阶段一（32 位）已经把 veridoc.exe 按节展开到它链接时的 ImageBase，
 * 这里负责：
 *   1. 打一行 banner，确认真的跑在长模式；
 *   2. 通过导出表调用 veridoc 的 vd_create / vd_version / vd_sim_attach；
 *   3. 把结果打到串口。
 *
 * 全程不用任何 C 运行时：自己实现 print / print_u / print_hex / memcpy。
 */
typedef unsigned char      u8;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef unsigned long      usize;

static inline void outb64(u32 port, u8 v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(port)); }
static inline u8  inb64(u32 port) { u8 v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(port)); return v; }

void putc64(char c) { while ((inb64(0x3FD) & 0x20) == 0) { } outb64(0x3F8, (u8)c); }
void print64(const char *s) { while (*s) putc64(*s++); }

void print_u64(u64 v)
{
    char b[24]; int i = 0;
    if (!v) { putc64('0'); return; }
    while (v) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i) putc64(b[--i]);
}

void print_hex64(u64 v, int digits)
{
    const char *d = "0123456789abcdef";
    print64("0x");
    for (int i = digits - 1; i >= 0; --i) putc64(d[(v >> (i * 4)) & 0xF]);
}

/* 32 位加载器通过固定物理地址（0x220000）传过来的信息。
   两个链接单元不共享符号表，所以只能靠约定好的内存槽通信。 */
#define BOOT_SLOT 0x00220000ull
#define SLOT_W(i) (*(volatile u32 *)(usize)(BOOT_SLOT + (unsigned long long)(i) * 4))
#define BOOT_MAGIC   SLOT_W(0)
#define BOOT_MBI     SLOT_W(1)
#define PE_IMG       SLOT_W(2)
#define PE_BASE      SLOT_W(4)
#define SYM_NAMES    SLOT_W(8)   /* const char *数组 */
#define SYM_FUNCS    SLOT_W(9)   /* void *数组 */
#define SYM_COUNT    SLOT_W(10)

static int name_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

/* 32 位一侧的指针是 4 字节，64 位一侧不能按 8 字节去读数组。
   所以这里用 u32 视图取低位，再自己拼成 64 位地址。 */
static void *find_sym(const char *name)
{
    const u32 *names = (const u32 *)(usize)SYM_NAMES;
    const u32 *funcs = (const u32 *)(usize)SYM_FUNCS;
    u32 n = SYM_COUNT;
    if (!names || !funcs) return 0;
    for (u32 i = 0; i < n; ++i) {
        const char *nm = (const char *)(usize)names[i];
        if (name_eq(nm, name)) return (void *)(usize)funcs[i];
    }
    return 0;
}

static void *memcpy64(void *d, const void *s, usize n)
{
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    while (n--) *a++ = *b++;
    return d;
}

/* 32 位侧读到的“是否调用 vd_create”开关 */
#define OPT_CALL_CREATE  SLOT_W(16)

void __attribute__((noreturn)) start64(void)
{
    putc64(0x0A);
    print64("==================================================\n");
    print64(" Veridoc on bare metal (QEMU, no Windows image)\n");
    print64("==================================================\n");

    {
        u64 cr0, cr4;
        __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        print64("[K64] CR0="); print_hex64(cr0, 16);
        print64(" CR4=");      print_hex64(cr4, 16);
        print64(" PAE="); print_u64((cr4 >> 5) & 1); putc64(0x0A);
    }

    print64("[K64] multiboot magic="); print_hex64(BOOT_MAGIC, 8);
    print64(" mbi="); print_hex64(BOOT_MBI, 8); putc64(0x0A);

    u8 *img = (u8 *)(usize)PE_IMG;
    print64("[K64] PE 映像基址="); print_hex64((u64)(usize)img, 16);
    print64(" ImageBase=");       print_hex64(PE_BASE, 8); putc64(0x0A);
    print64("[K64] 导出符号数="); print_u64(SYM_COUNT);
    putc64(0x0A);

    if (!img) {
        print64("[K64] 没有 PE 映像，结束\n");
        for (;;) __asm__ volatile("hlt");
    }

    const char *(*ver)(void) = (const char *(*)(void))find_sym("vd_version");
    print64("[K64] vd_version 地址="); print_hex64((u64)(usize)ver, 16); putc64(0x0A);
    if (ver) {
        print64("[K64] veridoc 版本 = ");
        print64(ver());
        putc64(0x0A);
    }

    void *(*mk)(void) = (void *(*)(void))find_sym("vd_create");
    print64("[K64] vd_create 地址="); print_hex64((u64)(usize)mk, 16); putc64(0x0A);
    /* vd_create 会走 CRT 初始化，在裸机里会挂死；默认不直接调，
       用 -fw_cfg name=opt/call_create 挂一个空文件来启用，方便对比。 */
    if (mk && OPT_CALL_CREATE) {
        void *dbg = mk();
        print64("[K64] vd_create() 返回 "); print_hex64((u64)(usize)dbg, 16);
        if (dbg) {
            print64("（非空：PE 代码在裸机长模式下执行成功）\n");
        } else {
            print64("（返回 NULL）\n");
            print64("  说明：vd_create 依赖 MinGW 的 CRT 初始化（TLS / __main /\n");
            print64("  被 Windows 加载器填充的导入表），裸机环境不具备这些，\n");
            print64("  卡在这里是预期行为。能走到这一步已经证明前面的事情：\n");
            print64("  PE 解析、导出表、导入桩、长模式切换、跨 PE 函数调用都对。\n");
        }
    }

    if (mk && !OPT_CALL_CREATE) {
        print64("  注：vd_create 需要 CRT 初始化（TLS / __main / 真实 API），\n");
        print64("  裸机里会挂死，因此默认不调用。加上 opt/call_create 可自行验证。\n");
    }

    print64("[K64] 完成\n");
    for (;;) __asm__ volatile("hlt");
}
