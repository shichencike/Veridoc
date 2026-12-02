/*
 * main.c - Veridoc 交互式 CLI
 *
 * 提供人类可读的命令输入与干净的结构化输出。
 */
#include "veridoc.h"
#include "docs.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef VD_NO_READLINE
#  include <readline/readline.h>
#  include <readline/history.h>
#endif

#define COLOR_RESET  "\033[0m"
#define COLOR_GREEN  "\033[32m"
#define COLOR_CYAN   "\033[36m"
#define COLOR_YELLOW "\033[33m"
#define COLOR_RED    "\033[31m"
#define COLOR_BOLD   "\033[1m"

static vd_debugger_t *g_dbg = NULL;

static void print_error(const char *msg);
static void print_status(const char *msg);
static void dispatch(char *line);
static int parse_addr_arg(const char *s, unsigned long long *out);

/* ------------------------------------------------------------------ */
/* self-test：不依赖任何操作系统的核心自检                            */
/*                                                                    */
/* 用途一：首次在 Windows 上运行时，先确认调试器本身是好的，再怀疑    */
/*         权限或目标进程。                                           */
/* 用途二：在没有 Windows 镜像的环境里（QEMU / 裸机加载器）验证       */
/*         后端代码真的能执行，而不是"能编译=能用"。                  */
/* ------------------------------------------------------------------ */

/*
 * debug <地址|函数名>：直接调用目标进程里的一个函数。
 *
 * 这是"让它执行对应的代码"最直接的形式——不必知道函数签名，只按
 * SysV x64 约定把前 4 个参数置 0 后调用、再把返回值打印出来。
 * 典型用途：在崩溃现场调用程序自己的校验/打印函数，观察它返回什么。
 *
 * 约束：
 *   - 只支持返回整数、参数不超过 4 个整数的函数；
 *   - 调用期间会临时把目标线程的栈换成 Debugger 分配的一小段，
 *     返回后恢复原 rip / rsp / rbp，因此不会破坏现场；
 *   - Windows 侧按 Win64 约定走 rcx/rdx/r8/r9 + 32 字节影子空间，
 *     参数同样限 4 个。
 */
static void cmd_debug(const char *arg)
{
    if (!arg || !*arg) { printf("用法: debug <函数名|0x地址> [参数...]\n"); return; }
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }

    /* 拆出函数名与最多 4 个整数参数 */
    char name[256];
    size_t n = 0;
    while (arg[n] && !isspace((unsigned char)arg[n]) && n < sizeof(name) - 1) ++n;
    memcpy(name, arg, n);
    name[n] = '\0';

    unsigned long long argv[4] = {0, 0, 0, 0};
    int nargs = 0;
    const char *p = arg + n;
    while (*p && nargs < 4) {
        while (*p && isspace((unsigned char)*p)) ++p;
        if (!*p) break;
        char *end = NULL;
        argv[nargs] = strtoull(p, &end, 0);
        if (end == p) break;
        ++nargs;
        p = end;
    }

    unsigned long long addr = 0;
    if (parse_addr_arg(name, &addr) != 0) {
        unsigned long sym = 0;
        if (vd_resolve_symbol(g_dbg, name, &sym) != VD_OK || sym == 0) {
            print_error("找不到该函数");
            return;
        }
        addr = (unsigned long long)sym + vd_load_base(g_dbg);
    }

    unsigned long long ret = 0;
    vd_status_t st = vd_call(g_dbg, addr, &ret, nargs,
                             argv[0], argv[1], argv[2], argv[3]);
    if (st == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "%s() 返回 %llu (0x%llx)\n",
               name, ret, ret);
    else if (st == VD_ERR_NOTSUP)
        print_error("当前平台暂不支持在目标进程内调用函数");
    else
        print_error("调用失败（函数可能崩溃，或调用约定不匹配）");
}

static volatile unsigned long g_selftest_sink;

static int selftest_run(void)
{
    int pass = 0, fail = 0;
    char msg[128];

    /* 1. 实例创建与销毁 */
    vd_debugger_t *d = vd_create();
    if (d && vd_pid(d) < 0) { ++pass; }
    else { ++fail; printf("  [x] vd_create\n"); }

    /* 2. 未加载时的状态查询不应崩溃 */
    if (d && !vd_is_running(d)) { ++pass; }
    else { ++fail; printf("  [x] vd_is_running\n"); }

    /* 3. 版本串非空 */
    const char *v = vd_version();
    if (v && *v) { ++pass; }
    else { ++fail; printf("  [x] vd_version\n"); }

    /* 4. 纯算术：验证 PE 里的代码真的被执行了，而不是只看导出表 */
    unsigned long acc = 0;
    for (unsigned long i = 0; i < 1000; ++i) acc += i;
    if (acc == 499500UL) { ++pass; }
    else { ++fail; printf("  [x] 算术核心 acc=%lu\n", acc); }
    g_selftest_sink = acc;

    /* 5. 堆分配 */
    void *p1 = malloc(1024);
    void *p2 = malloc(4096);
    if (p1 && p2 && p1 != p2) { ++pass; }
    else { ++fail; printf("  [x] 堆分配\n"); }
    free(p1);
    free(p2);

    /* 6. 未载入符号时的查询应安全返回 */
    char fn[64];
    if (vd_addr_to_func(d, 0x1000, fn, sizeof(fn)) != VD_OK) { ++pass; }
    else { ++fail; printf("  [x] vd_addr_to_func 空表\n"); }

    vd_destroy(d);

    snprintf(msg, sizeof(msg), "自检完成：%d 项通过，%d 项失败", pass, fail);
    if (fail == 0) print_status(msg); else print_error(msg);
    return fail;
}

/* ------------------------------------------------------------------ */
/* 进程行为记录（trace）                                               */
/*                                                                    */
/* "现在停在哪"靠 where，"它到底走过哪些地方"靠这里：每停一次写一行，  */
/* 事后看文件就是一条执行路径，可以据此复现——崩溃前最后几行尤其有用。 */
/* ------------------------------------------------------------------ */

static FILE *g_trace = NULL;
static unsigned long g_trace_seq = 0;
static unsigned long long g_trace_start_us;
static char g_trace_path[512];
static const char *g_trace_hint = NULL;  /* 下一次 stop 记录使用的事件名 */

static void trace_close(void)
{
    if (g_trace) { fclose(g_trace); g_trace = NULL; }
}

static void trace_record(const char *event)
{
    if (!g_trace) return;

    double ms = (double)(vd_now_us() - g_trace_start_us) / 1000.0;

    unsigned long long rip = 0;
    char func[256] = "??";
    char file[512] = "";
    int line = 0;

    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) == VD_OK) {
        rip = regs.rip;
        if (vd_addr_to_func(g_dbg, rip, func, sizeof(func)) != VD_OK)
            snprintf(func, sizeof(func), "??");
        if (vd_addr_to_line(g_dbg, rip, file, sizeof(file), &line) != VD_OK)
            line = 0;
    }

    int sig = vd_caught_signal(g_dbg);
    char where[700];
    if (line > 0)
        snprintf(where, sizeof(where), "%s at %s:%d", func, file, line);
    else
        snprintf(where, sizeof(where), "%s", func);

    fprintf(g_trace, "%06lu %10.3f %-6d %-9s 0x%016llx %s",
            ++g_trace_seq, ms, vd_current_thread(g_dbg), event, rip, where);
    if (sig > 0)
        fprintf(g_trace, "  signal=%s(%d)", vd_signal_name(sig), sig);
    fputc('\n', g_trace);
    fflush(g_trace);   /* 崩溃时最后几行不能留在缓冲区里 */
}

static void cmd_trace(const char *arg)
{
    if (!arg || !*arg) {
        if (g_trace)
            printf("trace: 正在记录到 %s（已写 %lu 条）\n", g_trace_path, g_trace_seq);
        else
            printf("trace: 未开启。用法: trace on <文件> | trace off\n");
        return;
    }

    if (strncmp(arg, "on", 2) == 0 && (arg[2] == '\0' || isspace((unsigned char)arg[2]))) {
        const char *path = arg + 2;
        while (*path && isspace((unsigned char)*path)) ++path;
        if (!*path) path = "veridoc-trace.log";

        trace_close();
        g_trace = fopen(path, "w");
        if (!g_trace) { print_error("无法写入 trace 文件"); return; }

        snprintf(g_trace_path, sizeof(g_trace_path), "%s", path);
        g_trace_start_us = vd_now_us();
        g_trace_seq = 0;
        fprintf(g_trace, "# Veridoc trace\n");
        fprintf(g_trace, "# seq      time(ms) thr    event     address            location\n");
        fflush(g_trace);
        print_status("开始记录进程行为");
    } else if (strcmp(arg, "off") == 0) {
        if (!g_trace) { print_error("trace 未开启"); return; }
        trace_close();
        print_status("已停止记录");
    } else {
        printf("用法: trace on <文件> | trace off\n");
    }
}

/*
 * source <文件>：从脚本读命令并逐条执行。
 *
 * 调试的可复现性一半在"程序怎么跑"（trace），另一半在"我敲了哪些命令"。
 * 把命令写进文件，下次 source 一遍就回到同样的现场；# 开头为注释，
 * 遇到 quit 提前结束（否则脚本会中途退出整个调试器）。
 */
static void cmd_source(const char *arg)
{
    if (!arg || !*arg) { printf("用法: source <脚本文件>\n"); return; }

    FILE *fp = fopen(arg, "r");
    if (!fp) { print_error("无法打开脚本文件"); return; }

    char line[1024];
    int executed = 0;
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p || *p == '#') continue;
        if (strcmp(p, "quit") == 0 || strcmp(p, "q") == 0) break;

        printf(COLOR_CYAN "veridoc> " COLOR_RESET "%s\n", p);
        dispatch(p);
        ++executed;
    }
    fclose(fp);

    char msg[64];
    snprintf(msg, sizeof(msg), "已执行 %d 条命令", executed);
    print_status(msg);
}

/* ------------------------------------------------------------------ */
/* 输出辅助                                                            */
/* ------------------------------------------------------------------ */

static void print_error(const char *msg)
{
    printf(COLOR_RED "错误: " COLOR_RESET "%s\n", msg);
}

static void print_status(const char *msg)
{
    printf(COLOR_GREEN "✓ " COLOR_RESET "%s\n", msg);
}

/* ------------------------------------------------------------------ */
/* 命令实现                                                            */
/* ------------------------------------------------------------------ */

static void print_location_header(void);
static void cmd_list(const char *arg);
static void render_displays(void);

static void cmd_load(const char *arg)
{
    if (!arg || !*arg) { printf("用法: load <可执行文件>\n"); return; }
    if (vd_load(g_dbg, arg) == VD_OK)
        print_status("已加载");
    else
        print_error("加载失败");
}

static void cmd_run(const char *arg)
{
    if (vd_is_running(g_dbg)) { print_error("程序仍在运行，请先 quit 再重新启动"); return; }
    char *args[64] = {0};
    int argc = 0;
    if (arg && *arg) {
        /* 按空格拆分参数 */
        size_t n = strlen(arg) + 1;
        char *copy = malloc(n);
        if (!copy) { print_error("内存不足"); return; }
        memcpy(copy, arg, n);
        char *tok = strtok(copy, " \t");
        while (tok && argc < 63) { args[argc++] = tok; tok = strtok(NULL, " \t"); }
        vd_set_args(g_dbg, args);
        free(copy);
    }
    if (vd_run(g_dbg) == VD_OK) {
        g_trace_hint = "run";
        print_status("程序已启动，停在入口处");
        print_location_header();
    } else
        print_error("启动失败（是否已 load？）");
}

/*
 * attach <pid>：接管一个已经在跑的进程。
 *
 * 先按 /proc/<pid>/exe（Windows 用 QueryFullProcessImageName）拿到映像路径
 * 装载符号，再调 vd_attach。不这么做的话，附加之后只能看到一串裸地址，
 * "改值"都得自己算偏移。
 *
 * 注意：attach 的进程调试器退出时只放手、不杀（见 vd_destroy）。
 */
static void cmd_attach(const char *arg)
{
    if (vd_is_running(g_dbg)) {
        print_error("已有进程在调试，请先 detach 或 quit");
        return;
    }
    if (!arg || !*arg) { printf("用法: attach <pid>\n"); return; }

    char *end = NULL;
    long pid = strtol(arg, &end, 0);
    if (pid <= 0 || (end && *end && !isspace((unsigned char)*end))) {
        print_error("pid 无效");
        return;
    }

    char exe[1024] = {0};
    if (vd_process_image((pid_t)pid, exe, sizeof(exe)) == VD_OK && exe[0]) {
        if (vd_load(g_dbg, exe) == VD_OK)
            printf("已从 %s 装载符号\n", exe);
        else
            printf("提示: 无法解析 %s 的调试信息，将只显示地址\n", exe);
    } else {
        printf("提示: 无法读取目标映像路径，将只显示地址\n");
    }

    if (vd_attach(g_dbg, (pid_t)pid) == VD_OK) {
        g_trace_hint = "attach";
        char msg[128];
        snprintf(msg, sizeof(msg), "已附加到进程 %ld", pid);
        print_status(msg);
        print_location_header();
    } else {
        print_error("附加失败：Windows 需以管理员运行（SeDebugPrivilege），"
                    "Linux 需 ptrace_scope 允许或同用户权限");
    }
}

/* detach：撤掉断点、放开进程，让它继续独立运行（不杀） */
static void cmd_detach(void)
{
    if (!vd_is_running(g_dbg)) { print_error("没有正在调试的进程"); return; }
    if (vd_detach(g_dbg) == VD_OK)
        print_status("已解除附加，目标进程继续独立运行");
    else
        print_error("解除附加失败");
}

/* inject：把 DLL / .so 注入当前调试的进程
 *
 * 和 attach 配合最顺手：attach 上去 → inject 一个模块 → 看它加载到哪。
 * 注入本身不改目标的停止位置，所以做完还能接着单步/看变量。 */
static void cmd_inject(const char *arg)
{
    if (!vd_is_running(g_dbg)) {
        print_error("没有正在调试的进程，先 run 或 attach");
        return;
    }
    if (!arg || !*arg) {
        printf("用法: inject <DLL 或 .so 的路径>\n");
        return;
    }

    unsigned long long base = 0;
    vd_status_t rc = vd_inject_dll(g_dbg, arg, &base);
    if (rc == VD_OK) {
        if (base)
            printf("已注入 %s，加载基址 0x%llx\n", arg, base);
        else
            printf("已执行注入流程，但目标返回的模块句柄为 0（加载失败，"
                   "检查路径是否为目标进程可见的绝对路径）\n");
    } else if (rc == VD_ERR_NOTSUP) {
        print_error("当前平台不支持注入（需要 Windows 的 LoadLibraryW 或 "
                    "POSIX 的 dlopen，且目标必须已停止）");
    } else {
        print_error("注入失败：目标可能拒绝写入，或缺少权限");
    }
}

/* 在参数中寻找独立的 "if" 关键字，拆分出「位置」与「条件」两部分 */
static const char *find_if_sep(const char *arg)
{
    for (const char *p = arg; *p; ++p) {
        if ((p == arg || isspace((unsigned char)p[-1])) &&
            p[0] == 'i' && p[1] == 'f' &&
            (p[2] == '\0' || isspace((unsigned char)p[2]) || p[2] == '('))
            return p;
    }
    return NULL;
}

static void cmd_break(const char *arg)
{
    if (!arg || !*arg) {
        printf("用法: break <函数名|0x地址|文件:行号> [if <条件表达式>]\n");
        return;
    }

    const char *sep = find_if_sep(arg);
    if (sep) {
        char loc[512], cond[512];
        size_t n = (size_t)(sep - arg);
        if (n == 0 || n >= sizeof(loc)) { print_error("断点位置无效"); return; }
        memcpy(loc, arg, n);
        loc[n] = '\0';
        while (n > 0 && isspace((unsigned char)loc[n - 1])) loc[--n] = '\0';

        const char *cp = sep + 2;
        while (*cp && isspace((unsigned char)*cp)) ++cp;
        if (!*cp) { print_error("条件表达式不能为空"); return; }
        if (strlen(cp) >= sizeof(cond)) { print_error("条件表达式过长"); return; }
        strcpy(cond, cp);

        if (vd_break_cond(g_dbg, loc, cond) == VD_OK)
            printf(COLOR_GREEN "✓ " COLOR_RESET "条件断点已设置: %s if %s\n", loc, cond);
        else
            print_error("无法设置条件断点（位置无效或该地址已有断点）");
        return;
    }

    if (vd_break(g_dbg, arg) == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "断点已设置: %s\n", arg);
    else
        print_error("无法设置断点（符号未找到或位置无效）");
}

static void cmd_tbreak(const char *arg)
{
    if (!arg || !*arg) { printf("用法: tbreak <函数名|0x地址|文件:行号>\n"); return; }
    if (vd_break_temp(g_dbg, arg) == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "一次性断点已设置: %s\n", arg);
    else
        print_error("无法设置断点（符号未找到或位置无效）");
}

static void cmd_until(const char *arg)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    vd_status_t st = vd_until(g_dbg, arg);
    if (st == VD_OK)
        printf("已运行到目标位置。\n");
    else if (st == VD_ERR_NOTFOUND)
        print_error("无法定位目标位置");
    else
        print_error("until 失败");
}

static void cmd_info_break(void)
{
    int count = 0;
    const vd_breakpoint_t *bps = vd_breakpoints(g_dbg, &count);
    if (!bps || count == 0) { printf("当前没有断点。\n"); return; }
    printf("%-4s %-18s %-24s %-8s %-28s %s\n",
           "编号", "地址", "位置", "命中", "条件", "状态");
    printf("%-4s %-18s %-24s %-8s %-28s %s\n",
           "----", "------------------", "------------------------", "--------",
           "----------------------------", "------");
    for (int i = 0; i < count; ++i) {
        char state[32];
        if (!bps[i].enabled) snprintf(state, sizeof(state), "禁用");
        else if (bps[i].temporary) snprintf(state, sizeof(state), "一次性");
        else snprintf(state, sizeof(state), "启用");
        printf("%-4d 0x%-16llx %-24s %-8d %-28s %s\n",
               i + 1, bps[i].addr,
               bps[i].location ? bps[i].location : "-",
               bps[i].hit_count,
               bps[i].condition ? bps[i].condition : "-",
               state);
    }
}

static void cmd_info_watch(void)
{
    int count = 0;
    const vd_watchpoint_t *ws = vd_watchpoints(g_dbg, &count);
    if (!ws || count == 0) { printf("当前没有监视点。\n"); return; }
    static const char *types[] = { "写", "读", "读写" };
    printf("%-4s %-18s %-8s %-8s %-24s %-8s %s\n",
           "编号", "地址", "宽度", "类型", "表达式", "命中", "寄存器");
    printf("%-4s %-18s %-8s %-8s %-24s %-8s %s\n",
           "----", "------------------", "--------", "--------",
           "------------------------", "--------", "------");
    for (int i = 0; i < count; ++i) {
        printf("%-4d 0x%-16llx %-8lu %-8s %-24s %-8d DR%d\n",
               i + 1, ws[i].addr, ws[i].size,
               types[ws[i].type >= 0 && ws[i].type <= 2 ? ws[i].type : 0],
               ws[i].expr ? ws[i].expr : "-", ws[i].hit_count, ws[i].dr);
    }
}

static void cmd_info_threads(void)
{
    if (!g_dbg || !vd_is_running(g_dbg)) {
        printf("程序未运行，没有线程。\n");
        return;
    }
    vd_thread_info_t *ts = NULL;
    int count = 0;
    if (vd_list_threads(g_dbg, &ts, &count) != VD_OK || count == 0) {
        printf("没有线程信息。\n");
        vd_threads_free(ts, count);
        return;
    }

    printf("%-2s %-4s %-8s %-6s %s\n", "", "编号", "TID", "状态", "位置");
    printf("%-2s %-4s %-8s %-6s %s\n", "", "----", "--------",
           "------", "--------------------------------");
    for (int i = 0; i < count; ++i) {
        const vd_thread_info_t *t = &ts[i];
        char loc[512];
        if (!t->stopped)
            snprintf(loc, sizeof(loc), "(运行中)");
        else if (t->line > 0) {
            const char *base = strrchr(t->file, '/');
            base = base ? base + 1 : t->file;
            snprintf(loc, sizeof(loc), "%s at %s:%d",
                     t->func[0] ? t->func : "??", base, t->line);
        } else if (t->pc)
            snprintf(loc, sizeof(loc), "0x%llx", t->pc);
        else
            snprintf(loc, sizeof(loc), "(无源码信息)");

        printf("%-2s %-4d %-8lld %-6s %s\n",
               t->current ? "*" : " ", t->number,
               (long long)t->tid,
               t->stopped ? "停止" : "运行", loc);
    }
    vd_threads_free(ts, count);
}

static void cmd_thread(const char *arg)
{
    if (!arg || !*arg) {
        int cur = vd_current_thread(g_dbg);
        if (cur > 0) printf("当前线程: %d（切换用 thread <编号>）\n", cur);
        else printf("用法: thread <编号>\n");
        return;
    }
    if (!g_dbg || !vd_is_running(g_dbg)) { print_error("程序未运行"); return; }

    int n = atoi(arg);
    if (vd_select_thread(g_dbg, n) == VD_OK) {
        printf(COLOR_GREEN "✓ " COLOR_RESET "已切换到线程 %d\n", n);
        char file[512] = {0};
        int line = 0;
        vd_regs_t regs;
        if (vd_get_regs(g_dbg, &regs) == VD_OK) {
            if (vd_addr_to_line(g_dbg, regs.rip, file, sizeof(file), &line) == VD_OK &&
                line > 0) {
                const char *base = strrchr(file, '/');
                base = base ? base + 1 : file;
                printf("源码: %s:%d\n", base, line);
            } else {
                printf("当前位置: 0x%llx\n", regs.rip);
            }
        }
    } else {
        print_error("无效的线程编号（或该线程未处于停止状态）");
    }
}


static void cmd_watch_impl(const char *arg, int type, const char *label)
{
    if (!arg || !*arg) { printf("用法: %s <表达式>\n", label); return; }
    if (vd_watch(g_dbg, arg, type) == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "%s已设置: %s\n", label, arg);
    else
        print_error("无法设置监视点（变量不可见、位于寄存器或硬件槽位已满）");
}

static void cmd_watch(const char *arg)  { cmd_watch_impl(arg, 0, "写监视点"); }
static void cmd_rwatch(const char *arg) { cmd_watch_impl(arg, 1, "读监视点"); }
static void cmd_awatch(const char *arg) { cmd_watch_impl(arg, 2, "读写监视点"); }

/* ASCII 大小写无关比较（标准 C，避免 strcasecmp 的平台差异） */
static int vd_strieq(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* 把信号名（SIGSEGV / segv / 11）解析为信号编号；失败返回 0 */
static int parse_signal(const char *name)
{
    if (!name || !*name) return 0;
    if (isdigit((unsigned char)*name)) return atoi(name);
    /* 与 vd_signal_name 的表格反向比较 */
    for (int s = 1; s <= 31; ++s) {
        const char *n = vd_signal_name(s);
        if (vd_strieq(name, n)) return s;
        /* 允许省略 SIG 前缀，如 segv */
        if (strncmp(n, "SIG", 3) == 0 && vd_strieq(name, n + 3)) return s;
    }
    return 0;
}

static void cmd_catch(const char *arg)
{
    if (!arg || !*arg) { printf("用法: catch <信号名|编号>，如 catch SIGSEGV\n"); return; }
    int signo = parse_signal(arg);
    if (signo <= 0) { print_error("未知信号，试用 catch SIGSEGV 或 catch 11"); return; }
    if (vd_catch(g_dbg, signo, arg) == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "已捕获信号: %s (%s)\n",
               vd_signal_name(signo), arg);
    else
        print_error("设置捕获点失败");
}

static void cmd_info_catch(void)
{
    int count = 0;
    const vd_catchpoint_t *cs = vd_catchpoints(g_dbg, &count);
    if (!cs || count == 0) { printf("当前没有捕获点。\n"); return; }
    printf("%-4s %-12s %-10s %-8s %s\n",
           "编号", "信号", "编号值", "命中", "状态");
    printf("%-4s %-12s %-10s %-8s %s\n",
           "----", "------------", "----------", "--------", "------");
    for (int i = 0; i < count; ++i) {
        printf("%-4d %-12s %-10d %-8d %s\n",
               i + 1, cs[i].name ? cs[i].name : vd_signal_name(cs[i].signo),
               cs[i].signo, cs[i].hit_count,
               cs[i].enabled ? "启用" : "禁用");
    }
}

static void cmd_delete(const char *arg)
{
    if (!arg || !*arg) { printf("用法: delete <编号> | delete watch <编号> | delete catch <编号>\n"); return; }

    if (strncmp(arg, "watch", 5) == 0 &&
        (arg[5] == '\0' || isspace((unsigned char)arg[5]))) {
        const char *p = arg + 5;
        while (*p && isspace((unsigned char)*p)) ++p;
        if (vd_delete_watchpoint(g_dbg, atoi(p)) == VD_OK)
            print_status("监视点已删除");
        else
            print_error("无效的监视点编号");
        return;
    }

    if (strncmp(arg, "catch", 5) == 0 &&
        (arg[5] == '\0' || isspace((unsigned char)arg[5]))) {
        const char *p = arg + 5;
        while (*p && isspace((unsigned char)*p)) ++p;
        if (vd_delete_catchpoint(g_dbg, atoi(p)) == VD_OK)
            print_status("捕获点已删除");
        else
            print_error("无效的捕获点编号");
        return;
    }

    int n = atoi(arg);
    if (vd_delete_breakpoint(g_dbg, n) == VD_OK)
        print_status("断点已删除");
    else
        print_error("无效的断点编号");
}

static void cmd_continue(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_continue(g_dbg) != VD_OK) { print_error("继续失败"); return; }
    if (!vd_is_running(g_dbg)) { printf("程序已退出。\n"); return; }
    g_trace_hint = "continue";
    int caught = vd_caught_signal(g_dbg);
    if (caught > 0)
        printf(COLOR_RED "✗ " COLOR_RESET "捕获到信号 " COLOR_BOLD "%s" COLOR_RESET
               " (%d)，程序已停在信号现场。\n", vd_signal_name(caught), caught);
    printf("已停止。输入 " COLOR_CYAN "where" COLOR_RESET " 查看位置。\n");
    print_location_header();
}

static void cmd_step(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_step(g_dbg) == VD_OK) {
        g_trace_hint = "step";
        printf("单步完成（下一行）。\n");
        print_location_header();
    } else
        print_error("单步失败");
}

static void cmd_next(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_next(g_dbg) == VD_OK) {
        g_trace_hint = "next";
        printf("单步（跳过调用，下一行）完成。\n");
        print_location_header();
    } else
        print_error("单步失败");
}

static void cmd_stepi(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_stepi(g_dbg) == VD_OK) {
        g_trace_hint = "stepi";
        printf("指令级单步完成。\n");
        print_location_header();
    } else
        print_error("指令级单步失败");
}

static void cmd_nexti(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_nexti(g_dbg) == VD_OK) {
        g_trace_hint = "nexti";
        printf("指令级单步（跳过调用）完成。\n");
        print_location_header();
    } else
        print_error("指令级单步失败");
}

static void cmd_finish(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    if (vd_finish(g_dbg) == VD_OK) {
        g_trace_hint = "finish";
        printf("已运行到函数返回。\n");
        print_location_header();
    }
    else
        print_error("finish 失败");
}

static void cmd_backtrace(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    int count = 0;
    int current = vd_frame_current(g_dbg);
    vd_frame_t *frames = vd_backtrace(g_dbg, 32, &count);
    if (!frames || count == 0) { printf("无法获取调用栈。\n"); return; }

    printf(COLOR_BOLD "调用栈 (" COLOR_RESET "%d 帧" COLOR_BOLD "):" COLOR_RESET "\n", count);
    for (int i = 0; i < count; ++i) {
        if (i == current)
            printf(COLOR_GREEN "=>" COLOR_RESET " ");
        else
            printf("   ");
        printf("#%d  ", i);
        if (frames[i].func)
            printf(COLOR_CYAN "%s" COLOR_RESET, frames[i].func);
        else
            printf("0x%llx", frames[i].addr);
        if (frames[i].file && frames[i].line > 0)
            printf("  at %s:%d", frames[i].file, frames[i].line);
        else if (frames[i].func)
            printf("  (0x%llx)", frames[i].addr);
        printf("\n");
    }
    vd_frames_free(frames, count);
}

static void cmd_frame(const char *arg)
{
    if (!arg || !*arg) {
        printf("当前帧: #%d（用 frame <编号> 选择，或 up/down 移动）\n",
               vd_frame_current(g_dbg));
        return;
    }
    int level = atoi(arg);
    if (vd_frame_select(g_dbg, level) == VD_OK)
        printf("当前帧: #%d\n", level);
    else
        print_error("无效的帧编号");
}

static void cmd_up(const char *arg)
{
    (void)arg;
    int next = vd_frame_current(g_dbg) + 1;
    if (vd_frame_select(g_dbg, next) == VD_OK)
        printf("当前帧: #%d\n", next);
    else
        print_error("已经在最外层帧");
}

static void cmd_down(const char *arg)
{
    (void)arg;
    int next = vd_frame_current(g_dbg) - 1;
    if (next < 0) next = 0;
    if (vd_frame_select(g_dbg, next) == VD_OK)
        printf("当前帧: #%d\n", next);
    else
        print_error("无法移动到内层帧");
}

/* info frame：把当前选中帧的关键信息摊开。
   backtrace 只给"一行摘要"，想看这一帧保存的返回地址、帧基址、栈界时
   得有个地方查——这正是 gdb 的 info frame 干的事。 */
static void cmd_info_frame(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }

    int cur = vd_frame_current(g_dbg);
    int count = 0;
    vd_frame_t *frames = vd_backtrace(g_dbg, cur + 2, &count);
    if (!frames || count <= 0) {
        vd_frames_free(frames, count);
        print_error("无法读取调用栈");
        return;
    }
    if (cur < 0 || cur >= count) {
        vd_frames_free(frames, count);
        print_error("无效的帧编号");
        return;
    }
    vd_frame_t *f = &frames[cur];

    printf(COLOR_BOLD "帧 #%d" COLOR_RESET " (%s)\n", f->level,
           f->func ? f->func : "??");
    if (f->file && f->line > 0)
        printf("  源码位置  %s:%d\n", f->file, f->line);
    printf("  指令地址  0x%016llx\n", f->addr);
    printf("  帧基址    0x%016llx\n", f->rbp);
    printf("  栈指针    0x%016llx\n", f->rsp);

    /* 当前帧的栈指针就是实时 rsp；上层帧的 rsp 由 CFA 推出来 */
    if (cur == 0) {
        vd_regs_t regs;
        if (vd_get_regs(g_dbg, &regs) == VD_OK)
            printf("  实时 rip  0x%016llx  rsp=0x%016llx  rbp=0x%016llx\n",
                   regs.rip, regs.rsp, regs.rbp);
    }
    vd_frames_free(frames, count);
}

/* jump：把 PC 挪到指定位置，不重启进程。 */
static void cmd_jump(const char *arg)
{
    if (!arg || !*arg) {
        printf("用法: jump <函数名|文件:行号|0x地址>\n");
        return;
    }
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    vd_status_t st = vd_jump(g_dbg, arg);
    if (st == VD_OK) {
        printf(COLOR_GREEN "✓ " COLOR_RESET "已跳转到 %s\n", arg);
        print_location_header();
    } else if (st == VD_ERR_NOTFOUND) {
        print_error("无法定位该位置");
    } else {
        print_error("跳转失败");
    }
}

static void cmd_regs(void)
{
    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) != VD_OK) { print_error("无法读取寄存器"); return; }

    printf(COLOR_BOLD "寄存器:" COLOR_RESET "\n");
    const char *names[] = {"rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp",
                           "r8","r9","r10","r11","r12","r13","r14","r15","rip"};
    unsigned long long vals[] = {regs.rax,regs.rbx,regs.rcx,regs.rdx,regs.rsi,
        regs.rdi,regs.rbp,regs.rsp,regs.r8,regs.r9,regs.r10,regs.r11,
        regs.r12,regs.r13,regs.r14,regs.r15,regs.rip};
    for (size_t i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
        if (i % 3 == 0 && i > 0) printf("\n");
        printf("  " COLOR_YELLOW "%-4s" COLOR_RESET " = 0x%-16llx", names[i], vals[i]);
    }
    printf("\n");
}

/* 打印单行位置摘要：函数 + 源码行 + 当前行内容（有则带上） */
static void print_location_header(void)
{
    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) != VD_OK) return;

    /* 每停一次记一行：调用点覆盖 run/continue/step/next/finish/attach，
       正是所有"程序停下来"的时刻。具体事件名由调用方通过 hint 指定。 */
    const char *ev = g_trace_hint;
    g_trace_hint = NULL;
    trace_record(ev ? ev : (vd_caught_signal(g_dbg) > 0 ? "signal" : "stop"));

    char func[256] = {0};
    if (vd_addr_to_func(g_dbg, regs.rip, func, sizeof(func)) != VD_OK)
        snprintf(func, sizeof(func), "??");
    char file[512] = {0};
    int line = 0;
    if (vd_addr_to_line(g_dbg, regs.rip, file, sizeof(file), &line) == VD_OK && line > 0)
        printf(COLOR_CYAN "%s" COLOR_RESET " at %s:%d\n", func, file, line);
    else
        printf(COLOR_CYAN "%s" COLOR_RESET " at 0x%llx\n", func, regs.rip);

    /* 自动显示项：所有停止路径都经过这里，挂在这儿不会漏 */
    render_displays();
}

static void cmd_list(const char *arg)
{
    char *out = NULL;
    vd_status_t st = vd_list_source(g_dbg, arg, &out);
    if (st != VD_OK || !out) {
        if (st == VD_ERR_NOTFOUND)
            print_error("无法定位源码（文件不可读、无调试信息或行号非法）");
        else if (st == VD_ERR_STATE)
            print_error("程序未运行且无上次位置，请先 load/run 或指定 文件:行号");
        else
            print_error("list 失败");
        return;
    }
    printf("%s", out);
    vd_free(out);
}

static void cmd_disasm(const char *arg)
{
    unsigned long long addr = 0;
    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) == VD_OK) addr = regs.rip;
    size_t bytes = arg && *arg ? (size_t)atoi(arg) : 32;
    if (bytes == 0) bytes = 32;

    char *out = NULL;
    if (vd_disassemble(g_dbg, addr, bytes, &out) != VD_OK || !out) {
        print_error("反汇编失败");
        return;
    }
    printf(COLOR_BOLD "反汇编 @ 0x%llx:" COLOR_RESET "\n%s", addr, out);
    vd_free(out);
}

/* 取寄存器值，供地址表达式使用 */
static int addr_reg_value(const char *name, unsigned long long *out)
{
    if (!g_dbg) return -1;
    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) != VD_OK) return -1;
    const char *names[] = { "rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp","rip",
                            "r8","r9","r10","r11","r12","r13","r14","r15" };
    unsigned long long vals[] = { regs.rax,regs.rbx,regs.rcx,regs.rdx,regs.rsi,regs.rdi,
                                  regs.rbp,regs.rsp,regs.rip,regs.r8,regs.r9,regs.r10,
                                  regs.r11,regs.r12,regs.r13,regs.r14,regs.r15 };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(name, names[i]) == 0) { *out = vals[i]; return 0; }
    }
    return -1;
}

/* 解析用户地址表达式：0x 十六进制、十进制、寄存器（可带 $ 前缀），
 * 以及由它们组成的加法/减法链，如 `$rbp-16`、`$rsp+8`、`main+32`。
 *
 * 早先只认"一个寄存器名或一个数字"，想看栈上某个偏移就只能先 p rbp
 * 抄下地址再手动加——手抄地址是最容易出错的一步，抄错一个十六进制位
 * 读到的就是别的变量，还很难发现。 */
static int parse_addr_arg(const char *s, unsigned long long *out)
{
    if (!s || !*s) return -1;

    unsigned long long acc = 0;
    int have_term = 0;
    int sign = 1;
    const char *p = s;

    for (;;) {
        while (*p == ' ' || *p == '\t') ++p;

        unsigned long long v = 0;
        int dollar = (*p == '$');
        if (dollar) ++p;

        if (*p == '0' && (p[1] == 'x' || p[1] == 'X')) {
            char *end = NULL;
            v = strtoull(p + 2, &end, 16);
            if (end == p + 2) return -1;
            p = end;
        } else if (*p >= '0' && *p <= '9') {
            char *end = NULL;
            v = strtoull(p, &end, 10);
            if (end == p) return -1;
            p = end;
        } else {
            /* 标识符：寄存器名，或（不带 $ 时）尝试当作符号名 */
            const char *n0 = p;
            while (isalnum((unsigned char)*p) || *p == '_' || *p == '.') ++p;
            if (p == n0) return -1;
            char name[256];
            size_t n = (size_t)(p - n0);
            if (n >= sizeof(name)) return -1;
            memcpy(name, n0, n);
            name[n] = '\0';

            if (addr_reg_value(name, &v) == 0) {
                /* 寄存器 */
            } else if (!dollar && g_dbg) {
                /* 符号名：符号表里存的是相对地址（ELF 的 PIE 偏移 / PE 的 RVA），
                   必须加上加载基址才是运行时地址。漏了这一步会得到 0x1149
                   这种未重定位的值，跳过去必然 SIGSEGV。 */
                unsigned long sym = 0;
                if (vd_resolve_symbol(g_dbg, name, &sym) != VD_OK || sym == 0)
                    return -1;
                v = (unsigned long long)sym + vd_load_base(g_dbg);
            } else {
                return -1;
            }
        }

        acc = have_term ? (sign > 0 ? acc + v : acc - v) : v;
        have_term = 1;

        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0') break;
        if (*p == '+') { sign = 1; ++p; continue; }
        if (*p == '-') { sign = -1; ++p; continue; }
        return -1;
    }

    if (!have_term) return -1;
    *out = acc;
    return 0;
}

/* 内存查看：hex 字节 + ASCII，每行 16 字节 */
static void cmd_x(const char *arg)
{
    if (!arg || !*arg) {
        printf("用法: x <地址表达式> [字节数]\n");
        printf("  地址表达式支持寄存器与符号，可带 +/- 偏移，例如 "
               "x $rbp-16、x $rsp + 32 64、x main\n");
        return;
    }
    if (!g_dbg || !vd_is_running(g_dbg)) { print_error("程序未运行"); return; }

    char expr[512];
    if (strlen(arg) >= sizeof(expr)) { print_error("表达式过长"); return; }
    strcpy(expr, arg);

    unsigned long long addr = 0;
    size_t bytes = 64;

    /* 先整体当表达式解析。这一步很关键：`x $rbp - 16` 里空格是表达式的
       一部分，若像原先那样遇到空白就切，地址会变成 `$rbp`、剩下的
       `- 16` 被当成字节数，读出来的是整个栈帧而不是目标变量。 */
    if (parse_addr_arg(expr, &addr) != 0) {
        /* 整体解析失败，才认为末尾跟了一个字节数：从最后一个空白处切开，
           尾段必须是纯数字，头段必须是合法地址表达式。 */
        char *sp = strrchr(expr, ' ');
        char *tab = strrchr(expr, '\t');
        if (tab > sp) sp = tab;
        if (!sp) { print_error("无效地址"); return; }

        char *tail = sp + 1;
        char *end = NULL;
        unsigned long long v = strtoull(tail, &end, 0);
        if (end == tail || *end != '\0' || v == 0 || v > 4096) {
            print_error("无效地址（末尾若是字节数，须为 1-4096）");
            return;
        }
        *sp = '\0';
        if (parse_addr_arg(expr, &addr) != 0) { print_error("无效地址"); return; }
        bytes = (size_t)v;
    }

    unsigned char *buf = (unsigned char *)malloc(bytes);
    if (!buf) { print_error("内存分配失败"); return; }
    if (vd_read_mem(g_dbg, addr, buf, bytes) != VD_OK) {
        print_error("无法读取该地址的内存");
        free(buf);
        return;
    }

    printf(COLOR_BOLD "内存 @ 0x%llx (%zu 字节):" COLOR_RESET "\n", addr, bytes);
    for (size_t off = 0; off < bytes; off += 16) {
        printf("0x%016llx  ", addr + off);
        for (size_t i = 0; i < 16; ++i) {
            if (off + i < bytes) printf("%02x ", buf[off + i]);
            else printf("   ");
            if (i == 7) printf(" ");
        }
        printf(" |");
        for (size_t i = 0; i < 16 && off + i < bytes; ++i) {
            unsigned char ch = buf[off + i];
            putchar(ch >= 0x20 && ch <= 0x7e ? (int)ch : '.');
        }
        printf("|\n");
    }
    free(buf);
}

static void cmd_print(const char *arg)
{
    if (!arg || !*arg) { printf("用法: print <表达式>\n"); return; }
    char *out = NULL;
    if (vd_eval(g_dbg, arg, &out) == VD_OK && out) {
        printf("%s = %s\n", arg, out);
        vd_free(out);
    } else {
        printf("%s = " COLOR_YELLOW "<无法求值>" COLOR_RESET "\n", arg);
        if (out) vd_free(out);
    }
}

/* ---- display：每次停下自动打印的表达式 ---------------------------- */

#define VD_MAX_DISPLAY 32

static char *g_displays[VD_MAX_DISPLAY];
static int g_display_count = 0;

/* 在每次停下时统一渲染。挂在 print_location_header() 末尾，
   因为那是 run/continue/step/next/finish/attach 所有停止路径的汇合点，
   单点挂钩才不会漏掉某条路径。 */
static void render_displays(void)
{
    if (g_display_count == 0 || !g_dbg) return;
    for (int i = 0; i < g_display_count; ++i) {
        char *out = NULL;
        if (vd_eval(g_dbg, g_displays[i], &out) == VD_OK && out) {
            printf("  %d: %s = " COLOR_CYAN "%s" COLOR_RESET "\n",
                   i + 1, g_displays[i], out);
            vd_free(out);
        } else {
            printf("  %d: %s = " COLOR_YELLOW "<无法求值>" COLOR_RESET "\n",
                   i + 1, g_displays[i]);
            if (out) vd_free(out);
        }
    }
}

static void cmd_display(const char *arg)
{
    if (!arg || !*arg) {
        if (g_display_count == 0) { printf("当前没有自动显示项。\n"); return; }
        for (int i = 0; i < g_display_count; ++i)
            printf("%d: %s\n", i + 1, g_displays[i]);
        return;
    }
    if (g_display_count >= VD_MAX_DISPLAY) {
        print_error("自动显示项已满（最多 32 个）");
        return;
    }
    g_displays[g_display_count++] = strdup(arg);
    printf(COLOR_GREEN "✓ " COLOR_RESET "已加入自动显示 %d: %s\n",
           g_display_count, arg);
}

static void cmd_undisplay(const char *arg)
{
    if (!arg || !*arg) {
        if (g_display_count == 0) { printf("当前没有自动显示项。\n"); return; }
        cmd_display(NULL);
        printf("用法: undisplay <编号|all>\n");
        return;
    }
    if (strcmp(arg, "all") == 0) {
        for (int i = 0; i < g_display_count; ++i) free(g_displays[i]);
        g_display_count = 0;
        print_status("已清除全部自动显示项");
        return;
    }
    char *end = NULL;
    long n = strtol(arg, &end, 10);
    while (end && (*end == ' ' || *end == '\t')) ++end;
    if (!end || *end != '\0' || n < 1 || n > g_display_count) {
        print_error("无效的自动显示编号");
        return;
    }
    free(g_displays[n - 1]);
    for (int i = (int)n - 1; i < g_display_count - 1; ++i)
        g_displays[i] = g_displays[i + 1];
    g_display_count--;
    print_status("已移除");
}

/* ---- 断点属性：condition / ignore / enable / disable -------------- */

/* 解析命令开头的一个断点编号，返回 0 表示成功，*rest 指向其后的参数 */
static int parse_bp_number(const char *arg, int *num, const char **rest)
{
    if (!arg) return -1;
    while (*arg == ' ' || *arg == '\t') ++arg;
    char *end = NULL;
    long n = strtol(arg, &end, 10);
    if (end == arg || n < 1 || n > 100000) return -1;
    *num = (int)n;
    while (*end == ' ' || *end == '\t') ++end;
    *rest = end;
    return 0;
}

static void cmd_condition(const char *arg)
{
    int num = 0;
    const char *rest = NULL;
    if (parse_bp_number(arg, &num, &rest) != 0) {
        printf("用法: condition <断点编号> [条件表达式]（不带表达式表示清除条件）\n");
        return;
    }
    vd_status_t st = vd_break_set_condition(g_dbg, num, *rest ? rest : NULL);
    if (st != VD_OK) { print_error("无效的断点编号"); return; }
    if (*rest) printf(COLOR_GREEN "✓ " COLOR_RESET "断点 %d 条件改为: %s\n", num, rest);
    else       printf(COLOR_GREEN "✓ " COLOR_RESET "断点 %d 已清除条件\n", num);
}

static void cmd_ignore(const char *arg)
{
    int num = 0;
    const char *rest = NULL;
    if (parse_bp_number(arg, &num, &rest) != 0 || !*rest) {
        printf("用法: ignore <断点编号> <次数>\n");
        return;
    }
    char *end = NULL;
    long n = strtol(rest, &end, 10);
    while (end && (*end == ' ' || *end == '\t')) ++end;
    if (!end || *end != '\0' || n < 0) { print_error("次数须为非负整数"); return; }
    if (vd_break_set_ignore(g_dbg, num, (int)n) != VD_OK) {
        print_error("无效的断点编号");
        return;
    }
    if (n == 0) printf(COLOR_GREEN "✓ " COLOR_RESET "断点 %d 不再忽略命中\n", num);
    else        printf(COLOR_GREEN "✓ " COLOR_RESET "断点 %d 将忽略接下来 %ld 次命中\n", num, n);
}

/* enable / disable 支持多个编号与 "all" */
static void cmd_enable_disable(const char *arg, int enabled)
{
    const char *verb = enabled ? "启用" : "禁用";
    if (!arg || !*arg) {
        printf("用法: %s <断点编号...|all>\n", enabled ? "enable" : "disable");
        return;
    }
    if (strcmp(arg, "all") == 0) {
        int count = 0;
        vd_breakpoints(g_dbg, &count);
        for (int i = 1; i <= count; ++i) vd_break_set_enabled(g_dbg, i, enabled);
        printf(COLOR_GREEN "✓ " COLOR_RESET "已%s全部 %d 个断点\n", verb, count);
        return;
    }

    int changed = 0;
    const char *p = arg;
    while (*p) {
        int num = 0;
        const char *rest = NULL;
        if (parse_bp_number(p, &num, &rest) != 0) break;
        if (vd_break_set_enabled(g_dbg, num, enabled) != VD_OK) {
            printf(COLOR_YELLOW "断点 %d 不存在" COLOR_RESET "\n", num);
        } else {
            ++changed;
        }
        p = rest;
    }
    if (changed == 0) print_error("没有可操作的断点编号");
    else printf(COLOR_GREEN "✓ " COLOR_RESET "已%s %d 个断点\n", verb, changed);
}

static void cmd_info_locals(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    char **names = NULL, **values = NULL;
    int count = 0;
    if (vd_info_locals(g_dbg, &names, &values, &count) != VD_OK || count == 0) {
        printf("当前帧没有可求值的局部变量。\n");
        vd_locals_free(names, values, count);
        return;
    }
    printf(COLOR_BOLD "局部变量 (" COLOR_RESET "%d" COLOR_BOLD "):" COLOR_RESET "\n", count);
    for (int i = 0; i < count; ++i)
        printf("  %s = " COLOR_CYAN "%s" COLOR_RESET "\n", names[i], values[i]);
    vd_locals_free(names, values, count);
}

static void cmd_set(const char *arg)
{
    if (!arg || !*arg) { printf("用法: set <变量> = <值>\n"); return; }
    size_t n = strlen(arg) + 1;
    char *copy = malloc(n);
    if (!copy) { print_error("内存不足"); return; }
    memcpy(copy, arg, n);
    char *eq = strchr(copy, '=');
    if (!eq) { printf("用法: set <变量> = <值>\n"); free(copy); return; }
    *eq = '\0';

    char *name = copy;
    while (*name == ' ' || *name == '\t') ++name;
    char *ne = name + strlen(name);
    while (ne > name && (ne[-1] == ' ' || ne[-1] == '\t')) --ne;
    *ne = '\0';

    char *value = eq + 1;
    while (*value == ' ' || *value == '\t') ++value;
    char *ve = value + strlen(value);
    while (ve > value && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
    *ve = '\0';

    if (!*name || !*value) { printf("用法: set <变量> = <值>\n"); free(copy); return; }

    vd_status_t st = vd_set_variable(g_dbg, name, value);
    if (st == VD_OK)
        printf(COLOR_GREEN "✓ " COLOR_RESET "%s = %s\n", name, value);
    else if (st == VD_ERR_PARSE)
        print_error("无法解析数值");
    else if (st == VD_ERR_NOTSUP)
        print_error("该变量位于寄存器中或类型暂不支持写入");
    else
        print_error("设置失败（变量不在当前作用域？）");
    free(copy);
}

static void cmd_where(void)
{
    if (!vd_is_running(g_dbg)) { print_error("程序未运行"); return; }
    vd_regs_t regs;
    if (vd_get_regs(g_dbg, &regs) != VD_OK) { print_error("无法读取寄存器"); return; }

    printf("当前位置: " COLOR_CYAN "0x%llx" COLOR_RESET "\n", regs.rip);
    char func[256] = {0};
    if (vd_addr_to_func(g_dbg, regs.rip, func, sizeof(func)) == VD_OK)
        printf("函数: " COLOR_CYAN "%s" COLOR_RESET "\n", func);
    char file[512] = {0};
    int line = 0;
    if (vd_addr_to_line(g_dbg, regs.rip, file, sizeof(file), &line) == VD_OK)
        printf("源码: %s:%d\n", file, line);

    /* 把当前行源码一并给出：多数时候用户想看的正是“停在哪一行、那行写了什么” */
    printf("\n");
    cmd_list(NULL);

    int caught = vd_caught_signal(g_dbg);
    if (caught > 0)
        printf("\n提示: 停在信号现场（%s，编号 %d），可 " COLOR_CYAN "backtrace" COLOR_RESET
               " 看调用栈；\n      " COLOR_CYAN "continue" COLOR_RESET
               " 会把该信号交还给程序——有处理器则进入处理器，无处理器则按默认动作终止。\n",
               vd_signal_name(caught), caught);
}

/* ------------------------------------------------------------------ */
/* 命令分派                                                            */
/* ------------------------------------------------------------------ */

static void dispatch(char *line)
{
    /* 去掉首尾空白 */
    char *s = line;
    while (*s == ' ' || *s == '\t') ++s;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n')) --end;
    *end = '\0';
    if (!*s) return;

    /* 拆分命令与参数 */
    char *space = strchr(s, ' ');
    char cmd[64] = {0};
    char *arg = NULL;
    if (space) {
        size_t n = space - s;
        if (n >= sizeof(cmd)) n = sizeof(cmd) - 1;
        memcpy(cmd, s, n);
        cmd[n] = '\0';
        arg = space + 1;
        while (*arg == ' ') ++arg;
    } else {
        snprintf(cmd, sizeof(cmd), "%s", s);
    }

    if (strcmp(cmd, "load") == 0) cmd_load(arg);
    else if (strcmp(cmd, "run") == 0) cmd_run(arg);
    else if (strcmp(cmd, "trace") == 0) cmd_trace(arg);
    else if (strcmp(cmd, "selftest") == 0) selftest_run();
    else if (strcmp(cmd, "debug") == 0) cmd_debug(arg);
    else if (strcmp(cmd, "source") == 0 || strcmp(cmd, "src") == 0) cmd_source(arg);
    else if (strcmp(cmd, "attach") == 0) cmd_attach(arg);
    else if (strcmp(cmd, "detach") == 0) cmd_detach();
    else if (strcmp(cmd, "inject") == 0) cmd_inject(arg);
    else if (strcmp(cmd, "break") == 0) cmd_break(arg);
    else if (strcmp(cmd, "b") == 0) cmd_break(arg);
    else if (strcmp(cmd, "tbreak") == 0 || strcmp(cmd, "tb") == 0) cmd_tbreak(arg);
    else if (strcmp(cmd, "until") == 0 || strcmp(cmd, "u") == 0) cmd_until(arg);
    else if (strcmp(cmd, "watch") == 0) cmd_watch(arg);
    else if (strcmp(cmd, "rwatch") == 0) cmd_rwatch(arg);
    else if (strcmp(cmd, "awatch") == 0) cmd_awatch(arg);
    else if (strcmp(cmd, "catch") == 0) cmd_catch(arg);
    else if (strcmp(cmd, "info") == 0 && arg) {
        if (strcmp(arg, "break") == 0) cmd_info_break();
        else if (strcmp(arg, "locals") == 0) cmd_info_locals();
        else if (strcmp(arg, "watch") == 0) cmd_info_watch();
        else if (strcmp(arg, "catch") == 0) cmd_info_catch();
        else if (strcmp(arg, "threads") == 0) cmd_info_threads();
        else if (strcmp(arg, "frame") == 0) cmd_info_frame();
        else if (strcmp(arg, "registers") == 0 || strcmp(arg, "reg") == 0) cmd_regs();
        else printf("用法: info <break|locals|watch|catch|threads|frame|registers>\n");
    }
    else if (strcmp(cmd, "delete") == 0) cmd_delete(arg);
    else if (strcmp(cmd, "condition") == 0 || strcmp(cmd, "cond") == 0) cmd_condition(arg);
    else if (strcmp(cmd, "ignore") == 0) cmd_ignore(arg);
    else if (strcmp(cmd, "enable") == 0 || strcmp(cmd, "en") == 0) cmd_enable_disable(arg, 1);
    else if (strcmp(cmd, "disable") == 0 || strcmp(cmd, "dis") == 0) cmd_enable_disable(arg, 0);
    else if (strcmp(cmd, "display") == 0) cmd_display(arg);
    else if (strcmp(cmd, "undisplay") == 0) cmd_undisplay(arg);
    else if (strcmp(cmd, "thread") == 0 || strcmp(cmd, "th") == 0) cmd_thread(arg);
    else if (strcmp(cmd, "continue") == 0 || strcmp(cmd, "c") == 0) cmd_continue();
    else if (strcmp(cmd, "step") == 0 || strcmp(cmd, "s") == 0) cmd_step();
    else if (strcmp(cmd, "next") == 0 || strcmp(cmd, "n") == 0) cmd_next();
    else if (strcmp(cmd, "stepi") == 0 || strcmp(cmd, "si") == 0) cmd_stepi();
    else if (strcmp(cmd, "nexti") == 0 || strcmp(cmd, "ni") == 0) cmd_nexti();
    else if (strcmp(cmd, "finish") == 0) cmd_finish();
    else if (strcmp(cmd, "jump") == 0 || strcmp(cmd, "j") == 0) cmd_jump(arg);
    else if (strcmp(cmd, "backtrace") == 0 || strcmp(cmd, "bt") == 0) cmd_backtrace();
    else if (strcmp(cmd, "frame") == 0) cmd_frame(arg);
    else if (strcmp(cmd, "up") == 0) cmd_up(arg);
    else if (strcmp(cmd, "down") == 0) cmd_down(arg);
    else if (strcmp(cmd, "regs") == 0) cmd_regs();
    else if (strcmp(cmd, "disasm") == 0) cmd_disasm(arg);
    else if (strcmp(cmd, "list") == 0 || strcmp(cmd, "l") == 0) cmd_list(arg);
    else if (strcmp(cmd, "print") == 0 || strcmp(cmd, "p") == 0) cmd_print(arg);
    else if (strcmp(cmd, "x") == 0) cmd_x(arg);
    else if (strcmp(cmd, "set") == 0) cmd_set(arg);
    else if (strcmp(cmd, "where") == 0) cmd_where();
    else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "h") == 0) {
        if (arg && *arg) vd_doc_show(arg);
        else vd_doc_list();
    }
    else if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "q") == 0) {
        /* 由主循环处理 */
        printf("__QUIT__\n");
    }
    else {
        printf("未知命令: %s（输入 help 查看可用命令）\n", cmd);
    }
}

/* ------------------------------------------------------------------ */
/* Tab 补全（仅 readline 可用时）                                      */
/* ------------------------------------------------------------------ */

#ifndef VD_NO_READLINE
static char *cmd_completion(const char *text, int state)
{
    static int idx;
    static size_t len;
    if (!state) { idx = 0; len = strlen(text); }
    const vd_doc_t *docs = vd_doc_all();
    for (int i = idx; docs[i].name; ++i) {
        if (strncmp(docs[i].name, text, len) == 0) {
            size_t n = strlen(docs[i].name) + 1;
            char *dup = malloc(n);
            if (dup) memcpy(dup, docs[i].name, n);
            idx = i + 1;
            return dup;
        }
    }
    return NULL;
}

static char **cmd_completion_func(const char *text, int start, int end)
{
    (void)start; (void)end;
    rl_attempted_completion_over = 1;
    return rl_completion_matches(text, cmd_completion);
}
#endif /* !VD_NO_READLINE */

/* ------------------------------------------------------------------ */

static void usage(const char *prog)
{
    printf("Veridoc %s - 更符合人类的原生 C 调试器\n\n", vd_version());
    printf("用法:\n");
    printf("  %s                进入交互式调试器\n", prog);
    printf("  %s <可执行文件>    加载程序并进入交互式调试器\n", prog);
    printf("  %s -h              显示本帮助\n", prog);
    printf("\n进入后输入 help 查看命令，输入 quit 退出。\n");
}

int main(int argc, char **argv)
{
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        usage(argv[0]);
        return 0;
    }

    g_dbg = vd_create();
    if (!g_dbg) { fprintf(stderr, "创建调试器失败\n"); return 1; }

    if (argc >= 2) {
        if (vd_load(g_dbg, argv[1]) != VD_OK) {
            fprintf(stderr, "无法加载 %s\n", argv[1]);
            vd_destroy(g_dbg);
            return 1;
        }
        printf("已加载: %s\n", argv[1]);
    }

    printf(COLOR_BOLD "Veridoc %s" COLOR_RESET " - 输入 " COLOR_CYAN "help" COLOR_RESET
           " 查看命令，" COLOR_CYAN "quit" COLOR_RESET " 退出\n\n", vd_version());

#ifndef VD_NO_READLINE
    rl_attempted_completion_function = cmd_completion_func;
    char *line = NULL;
    while ((line = readline("veridoc> ")) != NULL) {
        if (*line) add_history(line);
        if (strcmp(line, "quit") == 0 || strcmp(line, "q") == 0) {
            free(line);
            break;
        }
        dispatch(line);
        free(line);
    }
#else
    /* 无 readline（Windows / Termux 精简构建）：用 fgets 提供基本交互 */
    char input[1024];
    for (;;) {
        printf("veridoc> ");
        fflush(stdout);
        if (!fgets(input, sizeof(input), stdin)) break;
        input[strcspn(input, "\r\n")] = '\0';
        if (strcmp(input, "quit") == 0 || strcmp(input, "q") == 0) break;
        if (*input) dispatch(input);
    }
#endif
    printf("\n");

    trace_record("quit");
    trace_close();
    vd_destroy(g_dbg);
    return 0;
}
