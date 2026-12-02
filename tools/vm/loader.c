/* loader.c - 32 位加载器：解析 PE、展开到内存、解析导出表
 *
 * 运行在 SeaBIOS 交接后的 32 位保护模式（A20 已开、分页未开），
 * 因此可以直接用 0x400000 附近的物理内存——这正是 PE 链接时的
 * ImageBase。先在这里把 veridoc.exe 装好，再由 64.c 切长模式跳进去。
 *
 * 编译：gcc -m32 -ffreestanding -nostdlib -std=c99
 */
typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long  usize;
typedef unsigned long long u64;

/* fwcfg.c */
void print(const char *s);
void print_u(u32 v);
void print_hex(u32 v, int digits);
u32  fw_load(const char *name, u8 *dst, u32 cap, u16 *out_key);

/* ------------------------------------------------------------------ */
/* 最简内存分配（后端初始化时会申请一些内存）                          */
/* ------------------------------------------------------------------ */
/* 堆放固定物理地址：.bss 膨胀会让栈落到 QEMU 未映射区间 */
#define HEAP_PHYS 0x01000000u
static u8 *const heap = (u8 *)(usize)HEAP_PHYS;
#define HEAP_SIZE (2u << 20)
static u32 heap_used;

void *malloc(unsigned long n)
{
    u32 a = ((u32)n + 15) & ~15u;
    if (heap_used + a > HEAP_SIZE) { print("[HEAP] OOM\n"); return 0; }
    u8 *p = heap + heap_used;
    heap_used += a;
    for (u32 i = 0; i < a; ++i) p[i] = 0;
    return p;
}
void *calloc(unsigned long n, unsigned long m) { return malloc(n * m); }
void free(void *p) { (void)p; }
void *realloc(void *p, unsigned long n) { (void)p; return malloc(n); }

/* ------------------------------------------------------------------ */
/* 打包的 PE 文件头（避免手工算偏移）                                  */
/* ------------------------------------------------------------------ */
#define PE_MAX_SECTIONS 32

typedef struct {
    u32 va, raw, rawsize, vsize, chars;
    char name[9];
} Sect;

static struct {
    u8    *img;          /* 映像在内存中的基址 */
    u32    base;         /* 链接时的 ImageBase */
    u32    entry;
    u32    size_image;
    Sect   sects[PE_MAX_SECTIONS];
    int    nsect;
} g;

static u32 rd32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u16 rd16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }

static void memcopy(void *d, const void *s, u32 n)
{
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    while (n--) *a++ = *b++;
}
static void memzero(void *d, u32 n) { u8 *a = (u8 *)d; while (n--) *a++ = 0; }

static int load_pe_at(const char *name, u8 *dst, u32 cap)
{
    u32 size = fw_load(name, dst, cap, 0);
    if (!size) { print("[PE] fw_cfg 里没有 "); print(name); print("\n"); return -1; }

    print("[PE] 读入 "); print(name); print("，"); print_u(size); print(" 字节\n");

    if (rd16(dst) != 0x5A4D) { print("[PE] 缺少 MZ 头\n"); return -1; }
    u32 lfanew = rd32(dst + 0x3C);
    u8 *nt = dst + lfanew;
    if (rd32(nt) != 0x00004550u) { print("[PE] 缺少 PE 签名\n"); return -1; }

    u16 machine    = rd16(nt + 4);
    u16 nsect      = rd16(nt + 6);
    u16 opt_size   = rd16(nt + 20);
    u8 *opt        = nt + 24;
    u16 opt_magic  = rd16(opt);

    /* PE32 与 PE32+ 的字段偏移不同，这里两者都要认 */
    u32 image_base, entry, size_image, size_header, dd_off;
    u64 image_base64;
    if (opt_magic == 0x20Bu) {          /* PE32+：ImageBase 是 8 字节 */
        entry        = rd32(opt + 16);
        image_base64 = (u64)rd32(opt + 24) | ((u64)rd32(opt + 28) << 32);
        size_image   = rd32(opt + 56);
        size_header  = rd32(opt + 60);
        dd_off       = 112;
    } else {                             /* PE32：ImageBase 是 4 字节 */
        entry        = rd32(opt + 16);
        image_base64 = rd32(opt + 28);
        size_image   = rd32(opt + 56);
        size_header  = rd32(opt + 60);
        dd_off       = 96;
    }
    /* 裸机演示不重定位：链接时必须用固定的低地址（-Wl,--image-base,0x400000） */
    image_base = (u32)image_base64;
    if (!image_base) { print("[PE] ImageBase 为 0（未指定 --image-base）\n"); }

    print("[PE] machine="); print_hex(machine, 4);
    print(" magic="); print_hex(opt_magic, 3);
    print(" base="); print_hex(image_base, 6);
    print(" entry="); print_hex(entry, 6);
    print(" size_image="); print_u(size_image);
    print(" size_header="); print_u(size_header); print("\n");

    g.img        = (u8 *)image_base;
    g.base       = image_base;
    g.entry      = entry;
    g.size_image = size_image;
    g.nsect      = 0;

    memzero(g.img, size_image);
    memcopy(g.img, dst, size_header);

    u8 *sp = opt + opt_size;
    for (int i = 0; i < nsect && i < PE_MAX_SECTIONS; ++i) {
        u8 *s = sp + i * 40;
        Sect *d = &g.sects[g.nsect++];
        { int k = 0; for (; k < 8 && s[k]; ++k) d->name[k] = (char)s[k]; d->name[k] = 0; }
        d->vsize   = rd32(s + 8);
        d->va      = rd32(s + 12);
        d->rawsize = rd32(s + 16);
        d->raw     = rd32(s + 20);
        d->chars   = rd32(s + 36);

        print("[PE] 节 "); print(d->name);
        print(" va="); print_hex(d->va, 6);
        print(" raw="); print_hex(d->raw, 6);
        print(" rawsz="); print_u(d->rawsize);
        print(" vsz="); print_u(d->vsize); print("\n");

        /* 节的落点是映像（g.img + va），源是暂存区（dst + raw）。
           早先这里误写成 dst + d->va，等于把节又拷回暂存区里，
           g.img 只有 PE 头、节数据全是 0——导出表解析出来 rva=0，
           日志上表现为"无导出表"，很容易误判成 PE 头解析写错了。 */
        if (d->rawsize && d->raw + d->rawsize <= size)
            memcopy(g.img + d->va, dst + d->raw, d->rawsize);
    }

    (void)dd_off;
    return 0;
}

/* 把 RVA 换算成映像内指针 */
static u8 *rva(u32 r) { return g.img + r; }

typedef struct { const char *name; void *fn; } sym_t;
static sym_t g_syms[256];
static int   g_nsyms;

static int name_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

static int parse_exports(void)
{
    u32 lfanew = rd32(g.img + 0x3C);
    u8 *nt  = g.img + lfanew;
    u8 *opt = nt + 24;
    u16 magic = rd16(opt);
    u32 dd_off = (magic == 0x20Bu) ? 112 : 96;
    u32 exp_rva  = rd32(opt + dd_off);
    u32 exp_size = rd32(opt + dd_off + 4);

    print("[PE] 导出目录 rva="); print_hex(exp_rva, 6);
    print(" size="); print_u(exp_size); print("\n");
    if (!exp_rva) { print("[PE] 无导出表\n"); return -1; }

    u8 *ed = rva(exp_rva);
    u32 nnames    = rd32(ed + 24);
    u32 funcs_rva = rd32(ed + 28);
    u32 names_rva = rd32(ed + 32);
    u32 ords_rva  = rd32(ed + 36);

    u32 *funcs = (u32 *)rva(funcs_rva);
    u32 *names = (u32 *)rva(names_rva);
    u16 *ords  = (u16 *)rva(ords_rva);

    print("[PE] 导出名称数="); print_u(nnames); print("\n");
    for (u32 i = 0; i < nnames && g_nsyms < 256; ++i) {
        const char *nm = (const char *)rva(names[i]);
        u32 f = funcs[ords[i]];
        g_syms[g_nsyms].name = nm;
        g_syms[g_nsyms].fn   = (void *)(g.base + f);
        ++g_nsyms;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 导入表：给 IAT 里的每个槽填上桩函数                                  */
/* ------------------------------------------------------------------ */
/* 裸机里没有 Windows 加载器，也没有 kernel32。vd_version() 本身不碰系统调用，
 * 但它和同一 .text 里的其它函数共享一张 IAT，IAT 不填就只是一串 0。
 * 这里把每个导入槽都指向同一个桩：桩只往串口打一行
 *   [IAT] <dll>!<函数名>
 * 然后死循环——这样能一眼看出"哪个 API 被真的调到了"，比静默崩溃好排查。 */
static const char *g_imp_dll;
static const char *g_imp_fn;

/* 定义在 fwcfg.c */
void print(const char *s);
void putc_serial(char c);

static void import_stub(void)
{
    print("\n[IAT] 调用了未实现的 API: ");
    print(g_imp_dll ? g_imp_dll : "?");
    print("!");
    print(g_imp_fn ? g_imp_fn : "?");
    print("\n");
    for (;;) { __asm__ volatile("hlt"); }
}

static int parse_imports(void)
{
    u32 lfanew = rd32(g.img + 0x3C);
    u8 *nt  = g.img + lfanew;
    u8 *opt = nt + 24;
    u16 magic  = rd16(opt);
    u32 dd_off = (magic == 0x20Bu) ? 112 : 96;
    u32 imp_rva = rd32(opt + dd_off + 8);   /* 导入目录是数据目录第 2 项 */

    print("[PE] 导入目录 rva="); print_hex(imp_rva, 6); print("\n");
    if (!imp_rva) return 0;

    /* IMAGE_IMPORT_DESCRIPTOR（20 字节）：
          +0 OriginalFirstThunk  +4 TimeDateStamp  +8 ForwarderChain
          +12 Name  +16 FirstThunk                                  */
    u8 *desc = rva(imp_rva);
    int total = 0;
    for (int i = 0; i < 32; ++i) {
        u32 oft      = rd32(desc + i * 20 + 0);
        u32 name_rva = rd32(desc + i * 20 + 12);
        u32 ft       = rd32(desc + i * 20 + 16);
        if (!name_rva || !ft) break;

        const char *dll = (const char *)rva(name_rva);
        /* PE32+ 的 thunk 是 8 字节一项，PE32 是 4 字节 —— 必须按位数走 */
        u8 *thunk = rva(oft ? oft : ft);
        u8 *iat   = rva(ft);
        u32 step  = (magic == 0x20Bu) ? 8u : 4u;

        int n = 0;
        for (;;) {
            u64 v = (step == 8)
                  ? ((u64)rd32(thunk) | ((u64)rd32(thunk + 4) << 32))
                  : (u64)rd32(thunk);
            if (!v) break;
            /* 按序名导入（最高位置 1）在裸机里没有意义，直接打桩 */
            ((u32 *)iat)[0] = (u32)(usize)&import_stub;
            if (step == 8) ((u32 *)iat)[1] = 0;
            thunk += step; iat += step; ++n; ++total;
        }
        print("[PE] 导入 "); print(dll); print(" "); print_u((u32)n); print(" 个函数\n");
    }
    print("[PE] 导入桩共 "); print_u((u32)total); print(" 个\n");
    return 0;
}

void *find_sym(const char *name)
{
    for (int i = 0; i < g_nsyms; ++i)
        if (name_eq(g_syms[i].name, name)) return g_syms[i].fn;
    return 0;
}

/* 给 64.c 用的接口 */
u8  *pe_image(void)      { return g.img; }
u32  pe_image_base(void) { return g.base; }

/* longmode.c：把结果写进 0x220000 的共享槽，供 64 位一侧读取 */
void publish_pe(u32 img, u32 base, u32 names, u32 funcs, u32 count);

int pe_preload(const char *name)
{
    /* 先读到一个临时缓冲区（fw_cfg 一次读完），再按节展开到 ImageBase。
       这里刻意用固定物理地址而不是 .bss 静态数组：.bss 是 NOBITS，QEMU 的
       -kernel 装载只映射文件里实际存在的部分，几 MB 的 .bss 会让后面的
       栈和页表落到未映射区，表现就是"日志打一半就断"。 */
#define STAGING_PHYS 0x00800000u   /* 8MB 处，避开 1MB 的镜像本体 */
    u8 *staging = (u8 *)(usize)STAGING_PHYS;
    if (load_pe_at(name, staging, 8u << 20) != 0) return -1;
    if (parse_exports() != 0) return -1;
    parse_imports();

    /* 导出表里的名字是 PE 映像内的指针，64 位一侧直接按绝对地址用即可 */
    static const char *names[256];
    static void       *funcs[256];
    int n = 0;
    for (int i = 0; i < g_nsyms && n < 256; ++i) {
        names[n] = g_syms[i].name;
        funcs[n] = g_syms[i].fn;
        ++n;
    }
    publish_pe((u32)(usize)g.img, g.base,
               (u32)(usize)names, (u32)(usize)funcs, (u32)n);

    /* slot 16：是否真的调用 vd_create（默认 0，理由见 k64.c） */
    {
        extern int fw_present(const char *name);
        *(volatile u32 *)(usize)0x00220040u = (u32)fw_present("opt/call_create");
    }
    print("[vdtest] 已发布 "); print_u((u32)n); print(" 个导出符号到共享槽\n");
    return 0;
}

/* 32 位侧能做的自检：先保证 PE 能被正确解析 */
void __attribute__((noreturn)) start32(u32 magic, u32 mbi)
{
    print("\n[vdtest] 进入 32 位保护模式 magic="); print_hex(magic, 8);
    print(" mbi="); print_hex(mbi, 8); print("\n");

    if (pe_preload("opt/veridoc.dll") != 0) {
        print("[vdtest] PE 预装载失败\n");
        for (;;) { __asm__ volatile("hlt"); }
    }

    print("[vdtest] alloc = ");   print_hex((u32)(usize)&malloc, 8); print("\n");
    print("[vdtest] 64 位阶段开始\n");
    enter_long_mode(magic, mbi);
}
