/*
 * inject_posix.c - POSIX 侧注入原语
 *
 * 编排逻辑在 src/inject_common.c；这里只处理和目标系统强相关的事。
 *
 * POSIX 没有 VirtualAllocEx，但注入只需要"目标进程里一块可写内存"。
 * 最省事又可靠的地方就是目标线程自己的栈：把 rsp 往下拨一段，
 * 空出来的那块既放参数、也放桩代码。栈本来就可读写，不用改保护位。
 */
#define _GNU_SOURCE 1   /* dl_iterate_phdr / dl_phdr_info 需要它，且必须在任何 include 之前 */

#include "internal.h"
#include "veridoc.h"

#include <dirent.h>
#include <dlfcn.h>
#include <link.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 本进程里查符号与库基址                                              */
/* ------------------------------------------------------------------ */

/* 算出 dlopen 在"本进程"里的地址。dlsym(RTLD_DEFAULT) 在部分链接方式下
 * 不可靠，所以显式 dlopen 具体库再查。 */
static void *local_symbol(const char *name)
{
    static const char *libs[] = { "libdl.so.2", "libc.so.6", 0 };
    for (int i = 0; libs[i]; ++i) {
        void *h = dlopen(libs[i], RTLD_LAZY);
        if (!h) continue;
        void *p = dlsym(h, name);
        if (p) return p;
    }
    return 0;
}

struct phdr_scan { const char *want; unsigned long long base; };

/* 只比库名（basename），不比完整路径：
 * dl_iterate_phdr 里可能是 "/lib/x86_64-linux-gnu/libc.so.6"，
 * 而 /proc/pid/maps 里是 "/usr/lib/x86_64-linux-gnu/libc.so.6"，
 * 两者指同一份文件——硬比路径会直接错过。 */
static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    struct phdr_scan *sc = (struct phdr_scan *)data;
    if (!info->dlpi_name || !info->dlpi_name[0]) return 0;

    const char *a = strrchr(info->dlpi_name, '/');
    const char *b = strrchr(sc->want, '/');
    a = a ? a + 1 : info->dlpi_name;
    b = b ? b + 1 : sc->want;

    if (strcmp(a, b) == 0) {
        sc->base = (unsigned long long)info->dlpi_addr;
        return 1;
    }
    return 0;
}

/* 找出某个地址落在本进程哪个已加载模块里，返回该模块的基址与名字。
 *
 * 这一步不能省：dlsym 拿到的 dlopen 究竟在 libc 还是 ld.so，取决于
 * 具体发行版与 glibc 版本（Ubuntu 的 dlopen 实际在 ld.so 里，而
 * _dl_find_dso_for_object 也在那儿）。如果拿 libc 的基址去减 ld.so 里的
 * 地址，得到的"偏移"是个纯垃圾——注入后表现为跳到一个不存在的函数上，
 * SIGSEGV 落在模块映像之外的地址。 */
struct addr_lookup { unsigned long long addr; unsigned long long base; const char *name; };

static int addr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    struct addr_lookup *lk = (struct addr_lookup *)data;
    unsigned long long base = (unsigned long long)info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        unsigned long long lo = base + ph->p_vaddr;
        unsigned long long hi = lo + ph->p_memsz;
        if (lk->addr >= lo && lk->addr < hi) {
            lk->base = base;
            lk->name = info->dlpi_name;
            return 1;
        }
    }
    return 0;
}

static unsigned long long local_module_of(void *addr, const char **out_name)
{
    struct addr_lookup lk;
    lk.addr = (unsigned long long)(size_t)addr;
    lk.base = 0;
    lk.name = NULL;
    dl_iterate_phdr(addr_cb, &lk);
    if (out_name) *out_name = lk.name;
    return lk.base;
}

static unsigned long long local_lib_base(const char *libpath)
{
    struct phdr_scan sc;
    sc.want = libpath;
    sc.base = 0;
    dl_iterate_phdr(phdr_cb, &sc);
    return sc.base;
}

/* 由 backend.c 提供：裸续跑到下一个断点 */
vd_status_t vd_inject_continue(vd_debugger_t *dbg, unsigned long long *out_rax);

/* ------------------------------------------------------------------ */
/* 注入原语                                                            */
/* ------------------------------------------------------------------ */


/* 在目标进程里找一条 `syscall; ret`（机器码 0f 05 c3）。
 *
 * 目标一定是动态链接的（否则注入本身也没意义），libc 里必然有若干
 * "syscall; ret" 这样的小桩。扫它的可执行段即可——比远程解析 ELF
 * 符号表省事得多，而且不受目标是否 strip 影响。
 * 返回这条 syscall 指令的地址（不是 ret 的）。 */
static unsigned long long vd_inject_syscall_addr(vd_debugger_t *dbg)
{
    if (!dbg) return 0;

    char maps[512];
    snprintf(maps, sizeof(maps), "/proc/%lld/maps", (long long)dbg->main_pid);
    FILE *f = fopen(maps, "r");
    if (!f) return 0;

    /* 找 libc 的可执行段 */
    unsigned long long seg_start = 0, seg_end = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        unsigned long long a = 0, b = 0;
        char perm[8] = {0}, rest[900] = {0};
        if (sscanf(line, "%llx-%llx %7s %899[^\n]", &a, &b, perm, rest) < 3) continue;
        if (perm[0] != 'r' || perm[2] != 'x') continue;      /* 要 r-xp */
        if (!strstr(rest, "libc")) continue;
        seg_start = a;
        seg_end = b;
        break;
    }
    fclose(f);
    if (!seg_start) return 0;

    /* 分段读，边读边找 0f 05 c3 */
    const size_t CHUNK = 64 * 1024;
    unsigned char *buf = malloc(CHUNK + 4);
    if (!buf) return 0;

    unsigned long long found = 0;
    for (unsigned long long addr = seg_start; addr < seg_end; addr += CHUNK) {
        size_t n = (size_t)(seg_end - addr < CHUNK ? seg_end - addr : CHUNK);
        if (vd_read_mem(dbg, addr, buf, n) != VD_OK) break;
        for (size_t i = 0; i + 2 < n; ++i) {
            if (buf[i] == 0x0F && buf[i + 1] == 0x05 && buf[i + 2] == 0xC3) {
                found = addr + i;
                break;
            }
        }
        if (found) break;
    }
    free(buf);
    return found;
}

/* 为什么不能借栈：x86-64 Linux 的栈页只有 RW 没有 X（NX），
 * 把桩写到栈上再跳过去，第一条指令就 SIGSEGV——而且崩在桩的入口，
 * 现象是"rip 恰好等于桩地址但什么都没执行"，很容易误判成桩写错了。
 *
 * 所以必须在目标进程里拿到一块**可执行**内存。POSIX 没有
 * VirtualAllocEx，只能远程发起一次 mmap 系统调用：
 *   1. 在目标栈上摆好 mmap 的参数（rax=9, rdi..r9）；
 *   2. 把 rip 指到目标进程自己 libc 里的一条 syscall 指令上；
 *   3. 用一个临时断点接住返回。
 * 这条路径对每个 arch 都要写一遍，但只需要一次，之后注入就干净了。 */
unsigned long long vd_inject_alloc(vd_debugger_t *dbg, size_t len)
{
    if (!dbg || !len) return 0;

    vd_regs_t saved;
    if (vd_get_regs(dbg, &saved) != VD_OK) return 0;

    /* 远程 mmap 需要的符号地址（目标进程里的） */
    unsigned long long syscall_addr = vd_inject_syscall_addr(dbg);
    if (!syscall_addr) return 0;

    size_t want = (len + 0xFFF) & ~(size_t)0xFFF;

    /* 参数放在目标当前栈顶下方 256 字节处，避开红区 */
    unsigned long long sp = (saved.rsp - 0x100) & ~0xFULL;

    vd_regs_t regs = saved;
    regs.rax = 9;                       /* __NR_mmap = 9 (x86-64) */
    regs.rdi = 0;                       /* addr = NULL，让内核选 */
    regs.rsi = (unsigned long long)want;/* length */
    regs.rdx = 7;                       /* PROT_READ|WRITE|EXEC */
    regs.r10 = 0x22;                    /* MAP_PRIVATE|MAP_ANONYMOUS */
    regs.r8  = (unsigned long long)-1;  /* fd = -1 */
    regs.r9  = 0;                       /* offset */
    regs.rip = syscall_addr;
    regs.rsp = sp;

    /* 在 syscall 之后那条指令上下一个断点，用来接住返回 */
    unsigned long long after = syscall_addr + 2;   /* syscall 指令 2 字节 */
    unsigned char orig = 0;
    if (vd_read_mem(dbg, after, &orig, 1) != VD_OK) return 0;
    unsigned char cc = 0xCC;
    if (vd_write_mem(dbg, after, &cc, 1) != VD_OK) return 0;

    if (vd_set_regs(dbg, &regs) != VD_OK) {
        vd_write_mem(dbg, after, &orig, 1);
        return 0;
    }

    unsigned long long rax = 0;
    vd_status_t rc = vd_inject_continue(dbg, &rax);
    vd_write_mem(dbg, after, &orig, 1);          /* 还原原字节 */
    vd_set_regs(dbg, &saved);                    /* 恢复现场 */

    if (rc != VD_OK) return 0;
    /* x86-64 的 mmap 失败会返回 -errno（高位全 1） */
    if ((long long)rax < 0 && (long long)rax > -4096) return 0;

    dbg->inject_rsp_saved = 1;
    dbg->inject_saved_rsp = saved.rsp;
    return rax;
}

void vd_inject_free(vd_debugger_t *dbg, unsigned long long addr, size_t len)
{
    (void)addr; (void)len;
    if (!dbg || !dbg->inject_rsp_saved) return;
    /* 栈不需要"释放"：注入收尾时会把整个寄存器现场写回去，rsp 自然复原 */
    dbg->inject_rsp_saved = 0;
}

/* 目标进程里 dlopen 的地址。
 *
 * 步骤：
 *   1. 在本进程里 dlsym 拿到 dlopen 的真实地址；
 *   2. 用 dl_iterate_phdr 反查它落在**哪个**已加载模块里（libc? ld.so?）；
 *   3. 偏移 = dlopen - 该模块基址；
 *   4. 在 /proc/<pid>/maps 里找目标进程里同名模块的基址，偏移相加。
 *
 * 第 2 步是必须的：早先版本直接拿 maps 里第一个 libc 的基址去减，
 * 在这台机器上 dlopen 其实住在 ld.so 里，减出来的是垃圾偏移，
 * 注入后直接 SIGSEGV 到一个映像之外的地址——看起来像"桩写错了"。 */
unsigned long long vd_inject_loadlib_addr(vd_debugger_t *dbg)
{
    if (!dbg) return 0;

    void *local = local_symbol("dlopen");
    if (!local) return 0;

    const char *mod_name = NULL;
    unsigned long long local_base = local_module_of(local, &mod_name);
    if (!local_base || !mod_name) return 0;

    const char *bn = strrchr(mod_name, '/');
    bn = bn ? bn + 1 : mod_name;
    if (!bn[0]) bn = "libc.so.6";       /* 主程序自身，理论上不会走到 */

    unsigned long long rva = (unsigned long long)(size_t)local - local_base;

    /* 在目标进程的 maps 里找同名模块的映射基址（只认偏移 0 的第一段） */
    char maps[512];
    snprintf(maps, sizeof(maps), "/proc/%lld/maps", (long long)dbg->main_pid);
    FILE *f = fopen(maps, "r");
    if (!f) return 0;

    char line[1024];
    unsigned long long target_base = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long start = 0;
        char perm[8] = {0}, off[32] = {0}, dev[32] = {0}, inode[32] = {0}, name[512] = {0};
        int got = sscanf(line, "%llx-%*x %7s %31s %31s %31s %511s",
                         &start, perm, off, dev, inode, name);
        if (got < 6) continue;
        if (perm[0] != 'r') continue;
        if (off[0] != '0') continue;            /* 只认偏移 0 的段 */

        const char *tb = strrchr(name, '/');
        tb = tb ? tb + 1 : name;
        if (strcmp(tb, bn) != 0) continue;

        target_base = start;
        break;
    }
    fclose(f);

    if (getenv("VD_INJECT_DEBUG"))
        fprintf(stderr,
                "[inject] dlopen 在 %s, 本进程 base=0x%llx rva=0x%llx, 目标 base=0x%llx\n",
                bn, local_base, rva, target_base);

    if (!target_base) return 0;
    return target_base + rva;
}

/* POSIX 的路径就是 UTF-8 char*，原样写过去 */
size_t vd_inject_path_to_wide(const char *path, void *buf, size_t buf_bytes)
{
    if (!path || !buf) return 0;
    size_t n = strlen(path) + 1;
    if (n > buf_bytes) return 0;
    memcpy(buf, path, n);
    return n;
}
