/*
 * api.c - 公共 API 实现
 *
 * 把内部的 ptrace / ELF / DWARF 能力包装成 veridoc.h 声明的稳定接口。
 */
#include "internal.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* 断点公共 API                                                        */
/* ------------------------------------------------------------------ */

vd_status_t vd_break(vd_debugger_t *dbg, const char *location)
{
    if (!dbg || !location) return VD_ERR_INVAL;

    unsigned long rel = 0;
    unsigned long long absolute = 0;
    int is_absolute = 0;  /* 用户直接给的运行时地址，不加基址 */

    /* 1. 十六进制地址（视为绝对运行时地址） */
    if (location[0] == '0' && (location[1] == 'x' || location[1] == 'X')) {
        char *end = NULL;
        absolute = strtoull(location, &end, 16);
        if (end == location || *end != '\0') return VD_ERR_PARSE;
        is_absolute = 1;
    }
    /* 2. 函数名（符号表相对地址，含 C++ 反修饰名）。
     *    必须先于"文件:行号"判断，否则 C++ 的 :: 会被误当成行号分隔符。 */
    else {
        unsigned long entry = vd_sym_lookup(dbg, location);
        if (entry) {
            /* 跳过函数 prologue：停在函数体第一行，此时帧指针已建立，
             * DWARF location 有效，调用栈也正确（与 gdb 默认行为一致）。 */
            rel = vd_prologue_end(dbg, entry);
        } else if (strchr(location, ':')) {
            /* 3. 文件:行（DWARF 相对地址） */
            char *colon = strrchr(location, ':');
            const char *p = colon + 1;
            int all_digits = *p != '\0';
            for (; *p; ++p)
                if (*p < '0' || *p > '9') { all_digits = 0; break; }
            if (!all_digits) return VD_ERR_NOTFOUND;
            char *file = vd_xmalloc(colon - location + 1);
            memcpy(file, location, colon - location);
            file[colon - location] = '\0';
            int line = atoi(colon + 1);
            rel = vd_addr_by_line(dbg, file, line);
            free(file);
            if (!rel) return VD_ERR_NOTFOUND;
        } else {
            return VD_ERR_NOTFOUND;
        }
    }

    unsigned long long runtime_addr = is_absolute ? absolute
                                                  : (unsigned long long)rel + dbg->load_base;
    if (vd_bp_common_insert(dbg, runtime_addr, location) != 0) return VD_ERR_SYSCALL;

    /* 记录相对地址，供 run 后（load_base 已知时）重新计算 */
    vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, runtime_addr);
    if (bp) bp->rel_addr = is_absolute ? 0 : rel;  /* 0 表示绝对地址，激活时不重算 */

    return VD_OK;
}

vd_status_t vd_break_cond(vd_debugger_t *dbg, const char *location,
                          const char *condition)
{
    if (!dbg || !location || !condition || !*condition) return VD_ERR_INVAL;
    int before = dbg->bp_count;
    if (vd_break(dbg, location) != VD_OK) return VD_ERR_NOTFOUND;
    /* 同地址已有断点时 vd_break 直接复用，不新增条目 */
    if (dbg->bp_count <= before) return VD_ERR_STATE;
    vd_breakpoint_t *bp = &dbg->bps[dbg->bp_count - 1];
    bp->condition = vd_xstrdup(condition);
    return VD_OK;
}

vd_status_t vd_break_temp(vd_debugger_t *dbg, const char *location)
{
    if (!dbg || !location) return VD_ERR_INVAL;
    int before = dbg->bp_count;
    if (vd_break(dbg, location) != VD_OK) return VD_ERR_NOTFOUND;
    /* 仅在新建条目时标记为一次性；复用已有永久断点时保持原样，避免误删 */
    if (dbg->bp_count > before)
        dbg->bps[dbg->bp_count - 1].temporary = 1;
    return VD_OK;
}

/* 在行号表中查找：地址严格大于 from_rel、行号严格大于 from_line、
   且与 from_file 同文件的最小地址。返回 0 表示没有（已在函数末尾）。 */
static unsigned long until_next_line(const vd_debugger_t *dbg,
                                     unsigned long from_rel, int from_line,
                                     const char *from_file)
{
    const char *base = strrchr(from_file, '/');
    base = base ? base + 1 : from_file;

    unsigned long best = 0;
    for (int i = 0; i < dbg->line_count; ++i) {
        const vd_line_entry_t *e = &dbg->lines[i];
        if (e->addr <= from_rel) continue;
        if (e->line <= from_line) continue;
        const char *fb = strrchr(e->file, '/');
        fb = fb ? fb + 1 : e->file;
        if (strcmp(fb, base) != 0) continue;
        if (best == 0 || e->addr < best) best = e->addr;
    }
    return best;
}

vd_status_t vd_until(vd_debugger_t *dbg, const char *spec)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    /* 带位置参数：等价于“临时断点 + 继续” */
    if (spec && *spec) {
        if (vd_break_temp(dbg, spec) != VD_OK) return VD_ERR_NOTFOUND;
        return vd_continue(dbg);
    }

    /* 无参数：运行到当前行之后（跳出循环） */
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    char file[512] = {0};
    int cur_line = 0;
    if (vd_addr_to_line(dbg, regs.rip, file, sizeof(file), &cur_line) != VD_OK ||
        cur_line <= 0) {
        /* 无行号信息：退化为 finish（跑完当前函数） */
        return vd_finish(dbg);
    }

    unsigned long cur_rel = (unsigned long)(regs.rip - dbg->load_base);
    unsigned long target = until_next_line(dbg, cur_rel, cur_line, file);
    if (target == 0) {
        /* 已是函数最后一行：跑完当前函数 */
        dbg->until_skip_addr = 0;
        return vd_finish(dbg);
    }

    /* 记录当前行断点地址：until 期间它在循环中会被反复命中，需要跳过 */
    vd_breakpoint_t *curbp = vd_bp_common_find_by_addr(dbg, regs.rip);
    dbg->until_skip_addr = curbp ? curbp->addr : 0;

    char loc[64];
    snprintf(loc, sizeof(loc), "0x%llx",
             (unsigned long long)target + dbg->load_base);
    if (vd_break_temp(dbg, loc) != VD_OK) {
        dbg->until_skip_addr = 0;
        return VD_ERR_SYSCALL;
    }
    return vd_continue(dbg);
}

/* 把 PC 跳到指定位置。
 *
 * 只改 rip，不碰栈与其他寄存器——这是"重跑一段代码"最短的路径：
 * 比如某次分支走错了，用 set 改掉判断条件，再 jump 回分支点，不用重启进程。
 * 前提是跳跃目标处的栈状态与当前一致（同一函数内的往回跳最安全）。 */
vd_status_t vd_jump(vd_debugger_t *dbg, const char *location)
{
    if (!dbg || !location || !*location) return VD_ERR_INVAL;
    if (!dbg->running) return VD_ERR_STATE;

    unsigned long long target = 0;
    int absolute = 0;

    if (location[0] == '0' && (location[1] == 'x' || location[1] == 'X')) {
        char *end = NULL;
        target = strtoull(location, &end, 16);
        if (end == location || *end != '\0') return VD_ERR_PARSE;
        absolute = 1;
    } else {
        unsigned long rel = vd_sym_lookup(dbg, location);
        if (rel) {
            target = rel;
        } else if (strchr(location, ':')) {
            char *colon = strrchr(location, ':');
            const char *p = colon + 1;
            int digits = *p != '\0';
            for (; *p; ++p)
                if (*p < '0' || *p > '9') { digits = 0; break; }
            if (!digits) return VD_ERR_NOTFOUND;
            char *file = vd_xmalloc(colon - location + 1);
            memcpy(file, location, colon - location);
            file[colon - location] = '\0';
            target = vd_addr_by_line(dbg, file, atoi(colon + 1));
            free(file);
            if (!target) return VD_ERR_NOTFOUND;
        } else {
            return VD_ERR_NOTFOUND;
        }
    }
    if (!absolute) target += dbg->load_base;

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;
    regs.rip = target;
    if (vd_set_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    dbg->stop_addr = target;
    vd_frame_reset(dbg);
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 源码级单步（step / next）                                            */
/*                                                                     */
/* 指令级原语由各平台后端提供（vd_stepi / vd_nexti）。这里在其上做     */
/* 「重复单步直到源码行变化」的包装：无行号信息时自动退化为指令级，    */
/* 与 gdb 的 step/next 语义一致。                                      */
/* ------------------------------------------------------------------ */

#define VD_LINE_STEP_MAX 20000   /* 单次行步进的指令上限，防御死循环 */

/* 单步陷阱的停止信号编号：POSIX SIGTRAP = 5，Win32 EXCEPTION_SINGLE_STEP 也映射为 5。
   这里用字面量以避免 Windows 头文件不含 SIGTRAP 的问题。 */
#define VD_TRAP_SIGNAL 5

static int vd_cur_line(const vd_debugger_t *dbg, char *file, size_t len, int *line)
{
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return 0;
    if (vd_addr_to_line(dbg, regs.rip, file, len, line) != VD_OK) return 0;
    return *line > 0;
}

static vd_status_t vd_line_step(vd_debugger_t *dbg, int over)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);

    char start_file[512];
    int start_line = 0;
    if (!vd_cur_line(dbg, start_file, sizeof(start_file), &start_line))
        return over ? vd_nexti(dbg) : vd_stepi(dbg);

    for (int i = 0; i < VD_LINE_STEP_MAX; ++i) {
        vd_status_t st = over ? vd_nexti(dbg) : vd_stepi(dbg);
        if (st != VD_OK) return st;
        if (!dbg->running) return VD_OK;
        /* 单步期间触发了其它信号（崩溃等）：立即停下交给用户 */
        if (dbg->stop_signal != VD_TRAP_SIGNAL) return VD_OK;

        char file[512];
        int line = 0;
        if (!vd_cur_line(dbg, file, sizeof(file), &line)) continue;
        if (line != start_line || strcmp(file, start_file) != 0)
            return VD_OK;
    }
    return VD_OK;
}

vd_status_t vd_step(vd_debugger_t *dbg) { return vd_line_step(dbg, 0); }
vd_status_t vd_next(vd_debugger_t *dbg) { return vd_line_step(dbg, 1); }

vd_status_t vd_watch(vd_debugger_t *dbg, const char *expr, int type)
{
    if (!dbg || !expr || !*expr) return VD_ERR_INVAL;
    if (!dbg->running || dbg->pid <= 0) return VD_ERR_STATE;

    unsigned long long addr = 0;
    unsigned long size = 0;
    if (vd_eval_expr_addr(dbg, expr, &addr, &size) != 0) return VD_ERR_NOTFOUND;
    if (vd_watch_common_add(dbg, addr, size, type, expr) != 0) return VD_ERR_NOTSUP;
    return VD_OK;
}

vd_status_t vd_delete_watchpoint(vd_debugger_t *dbg, int number)
{
    if (!dbg) return VD_ERR_INVAL;
    return vd_watch_common_remove(dbg, number) == 0 ? VD_OK : VD_ERR_NOTFOUND;
}

const vd_watchpoint_t *vd_watchpoints(const vd_debugger_t *dbg, int *count)
{
    if (!dbg) return NULL;
    if (count) *count = dbg->watch_count;
    return dbg->watches;
}

vd_status_t vd_delete_breakpoint(vd_debugger_t *dbg, int number)
{
    if (!dbg) return VD_ERR_INVAL;
    return vd_bp_common_remove(dbg, number) == 0 ? VD_OK : VD_ERR_NOTFOUND;
}

const vd_breakpoint_t *vd_breakpoints(const vd_debugger_t *dbg, int *count)
{
    if (!dbg) return NULL;
    if (count) *count = dbg->bp_count;
    return dbg->bps;
}

vd_breakpoint_t *vd_breakpoint_at(vd_debugger_t *dbg, int number)
{
    if (!dbg || !dbg->bps || number < 1 || number > dbg->bp_count) return NULL;
    return &dbg->bps[number - 1];
}

vd_status_t vd_break_set_condition(vd_debugger_t *dbg, int number,
                                   const char *condition)
{
    vd_breakpoint_t *bp = vd_breakpoint_at(dbg, number);
    if (!bp) return VD_ERR_NOTFOUND;
    free(bp->condition);
    bp->condition = (condition && *condition) ? vd_xstrdup(condition) : NULL;
    return VD_OK;
}

vd_status_t vd_break_set_ignore(vd_debugger_t *dbg, int number, int count)
{
    vd_breakpoint_t *bp = vd_breakpoint_at(dbg, number);
    if (!bp) return VD_ERR_NOTFOUND;
    if (count < 0) return VD_ERR_INVAL;
    bp->ignore_count = count;
    return VD_OK;
}

vd_status_t vd_break_set_enabled(vd_debugger_t *dbg, int number, int enabled)
{
    vd_breakpoint_t *bp = vd_breakpoint_at(dbg, number);
    if (!bp) return VD_ERR_NOTFOUND;

    enabled = enabled ? 1 : 0;
    if (bp->enabled == enabled) return VD_OK;
    bp->enabled = enabled;

    /* 程序运行中才需要动内存里的 int3；没跑起来时只改标志，
       下次 activate_all 会按 enabled 决定是否写入。 */
    if (dbg->running) {
        if (enabled) {
            if (!bp->activated) {
                unsigned long long word;
                if (vd_platform_read_word(dbg, bp->addr, &word) == 0) {
                    bp->orig_byte = word & 0xff;
                    vd_platform_write_word(dbg, bp->addr,
                                           (word & ~0xffULL) | 0xccULL);
                    bp->activated = 1;
                }
            }
        } else if (bp->activated) {
            vd_bp_restore_byte(dbg, bp);
        }
    }
    return VD_OK;
}

/* ---- 信号捕获点 ---- */

static const char *const vd_signal_names[] = {
    NULL, "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT",
    "SIGBUS", "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2",
    "SIGPIPE", "SIGALRM", "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT",
    "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", "SIGURG", "SIGXCPU",
    "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH", "SIGIO", "SIGPWR", "SIGSYS"
};

const char *vd_signal_name(int signo)
{
    static char buf[24];
    if (signo > 0 && signo < (int)(sizeof(vd_signal_names) / sizeof(vd_signal_names[0]))
        && vd_signal_names[signo])
        return vd_signal_names[signo];
    snprintf(buf, sizeof(buf), "SIG%d", signo);
    return buf;
}

vd_status_t vd_catch(vd_debugger_t *dbg, int signo, const char *name)
{
    if (!dbg || signo <= 0) return VD_ERR_INVAL;
    return vd_catch_common_add(dbg, signo, name) == 0 ? VD_OK : VD_ERR_INVAL;
}

vd_status_t vd_delete_catchpoint(vd_debugger_t *dbg, int number)
{
    if (!dbg) return VD_ERR_INVAL;
    return vd_catch_common_remove(dbg, number) == 0 ? VD_OK : VD_ERR_NOTFOUND;
}

const vd_catchpoint_t *vd_catchpoints(const vd_debugger_t *dbg, int *count)
{
    if (!dbg) return NULL;
    if (count) *count = dbg->catch_count;
    return dbg->catches;
}

int vd_caught_signal(const vd_debugger_t *dbg)
{
    return dbg ? dbg->catch_hit_signal : 0;
}

/* ------------------------------------------------------------------ */
/* 符号公共 API                                                        */
/* ------------------------------------------------------------------ */

/* 当前加载基址：PIE / PE 的运行时偏移，非 PIE 为 0。
   符号表给的是相对地址，运行期地址 = 基址 + 相对地址。 */
unsigned long long vd_load_base(const vd_debugger_t *dbg)
{
    return dbg ? dbg->load_base : 0;
}

vd_status_t vd_resolve_symbol(const vd_debugger_t *dbg, const char *name,
                              unsigned long *addr)
{
    if (!dbg || !name || !addr) return VD_ERR_INVAL;
    unsigned long a = vd_sym_lookup(dbg, name);
    if (!a) return VD_ERR_NOTFOUND;
    *addr = a;
    return VD_OK;
}

vd_status_t vd_resolve_line(const vd_debugger_t *dbg, const char *file,
                            int line, unsigned long *addr)
{
    if (!dbg || !file || line <= 0) return VD_ERR_INVAL;
    unsigned long a = vd_addr_by_line(dbg, file, line);
    if (!a) return VD_ERR_NOTFOUND;
    if (addr) *addr = a;
    return VD_OK;
}

vd_status_t vd_addr_to_line(const vd_debugger_t *dbg, unsigned long long addr,
                            char *file, size_t file_len, int *line)
{
    if (!dbg || !file || !line) return VD_ERR_INVAL;
    unsigned long rel = (unsigned long)(addr - dbg->load_base);
    return vd_line_by_addr(dbg, rel, file, file_len, line) == 0
               ? VD_OK : VD_ERR_NOTFOUND;
}

vd_status_t vd_addr_to_func(const vd_debugger_t *dbg, unsigned long long addr,
                            char *func, size_t func_len)
{
    if (!dbg || !func || func_len == 0) return VD_ERR_INVAL;
    unsigned long rel = (unsigned long)(addr - dbg->load_base);
    return vd_sym_by_addr(dbg, rel, func, func_len) == 0
               ? VD_OK : VD_ERR_NOTFOUND;
}

/* ------------------------------------------------------------------ */
/* 调用栈                                                              */
/* ------------------------------------------------------------------ */

vd_frame_t *vd_backtrace(const vd_debugger_t *dbg, int max_frames, int *count)
{
    if (!dbg || dbg->pid <= 0) { if (count) *count = 0; return NULL; }
    if (max_frames <= 0) max_frames = 32;

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) {
        if (count) *count = 0;
        return NULL;
    }

    vd_frame_t *frames = vd_xmalloc(sizeof(vd_frame_t) * max_frames);
    memset(frames, 0, sizeof(vd_frame_t) * max_frames);

    unsigned long long rbp = regs.rbp;
    unsigned long long rsp = regs.rsp;
    unsigned long long rip = regs.rip;
    int n = 0;

    for (int i = 0; i < max_frames; ++i) {
        frames[i].level = i;
        frames[i].addr = rip;
        frames[i].rbp = rbp;
        frames[i].rsp = rsp;

        unsigned long rel = (unsigned long)(rip - dbg->load_base);
        char func[256] = {0};
        if (vd_sym_by_addr(dbg, rel, func, sizeof(func)) == 0)
            frames[i].func = vd_xstrdup(func);

        char file[512] = {0};
        int line = 0;
        if (vd_line_by_addr(dbg, rel, file, sizeof(file), &line) == 0) {
            frames[i].file = vd_xstrdup(file);
            frames[i].line = line;
        }

        /* 当前帧的 CFA 即上一层调用者在此处的 rsp */
        vd_regs_t frame_regs = regs;
        frame_regs.rip = rip;
        frame_regs.rbp = rbp;
        frame_regs.rsp = rsp;
        unsigned long long cfa = vd_compute_cfa(dbg, &frame_regs, rel);
        if (!cfa) cfa = rbp + 16;

        /* rip 取返回地址：当前 rbp + 8 处存放的值 */
        unsigned long long ret = 0;
        if (vd_read_mem(dbg, rbp + sizeof(void *), &ret, sizeof(ret)) != VD_OK)
            break;
        if (ret == 0) break;

        /* 下一帧的 rbp */
        unsigned long long next_rbp = 0;
        if (vd_read_mem(dbg, rbp, &next_rbp, sizeof(next_rbp)) != VD_OK)
            break;
        if (next_rbp <= rbp) break;

        rip = ret;
        rbp = next_rbp;
        rsp = cfa;
        ++n;
        if (n >= max_frames) break;
    }

    if (count) *count = n;
    return frames;
}

void vd_frames_free(vd_frame_t *frames, int count)
{
    if (!frames) return;
    for (int i = 0; i < count; ++i) {
        free(frames[i].func);
        free(frames[i].file);
    }
    free(frames);
}

void vd_frame_reset(vd_debugger_t *dbg)
{
    if (!dbg) return;
    dbg->cur_frame = 0;
    dbg->frame_regs_valid = 0;
    memset(&dbg->frame_regs, 0, sizeof(dbg->frame_regs));
}

int vd_frame_current(const vd_debugger_t *dbg)
{
    return dbg ? dbg->cur_frame : 0;
}

vd_status_t vd_frame_select(vd_debugger_t *dbg, int level)
{
    if (!dbg || level < 0) return VD_ERR_INVAL;
    if (!dbg->running || dbg->pid <= 0) return VD_ERR_STATE;

    int count = 0;
    vd_frame_t *frames = vd_backtrace(dbg, level + 1 > 64 ? level + 1 : 64, &count);
    if (!frames || level >= count) {
        vd_frames_free(frames, count);
        return VD_ERR_INVAL;
    }

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) {
        vd_frames_free(frames, count);
        return VD_ERR_SYSCALL;
    }

    /* 上层帧只有 rip/rbp/rsp 可靠；其余寄存器沿用当前线程值。 */
    regs.rip = frames[level].addr;
    regs.rbp = frames[level].rbp;
    regs.rsp = frames[level].rsp;

    vd_frames_free(frames, count);

    dbg->cur_frame = level;
    dbg->frame_regs = regs;
    dbg->frame_regs_valid = 1;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 表达式求值                                                          */
/* ------------------------------------------------------------------ */

vd_status_t vd_eval(const vd_debugger_t *dbg, const char *expr, char **out)
{
    if (!dbg || !expr || !out) return VD_ERR_INVAL;
    *out = NULL;
    if (dbg->pid <= 0) return VD_ERR_STATE;

    char *end = NULL;

    /* 1. 十六进制整数 */
    if (expr[0] == '0' && (expr[1] == 'x' || expr[1] == 'X')) {
        unsigned long long v = strtoull(expr, &end, 16);
        if (end != expr && *end == '\0') {
            char buf[64];
            snprintf(buf, sizeof(buf), "0x%llx (%llu)", v, v);
            *out = vd_xstrdup(buf);
            return VD_OK;
        }
    }

    /* 2. 寄存器名（若已选择上层帧，则显示该帧的上下文） */
    vd_regs_t regs;
    int have_regs = 0;
    if (dbg->frame_regs_valid) {
        regs = dbg->frame_regs;
        have_regs = 1;
    } else if (vd_get_regs(dbg, &regs) == VD_OK) {
        have_regs = 1;
    }
    if (have_regs) {
        /* gdb 习惯写 `p $rax`：剥掉 `$` 再比对，让两种写法输出一致
           （都是 hex + 十进制），否则 `p rax` 与 `p $rax` 会给出两种格式。 */
        const char *re = (expr[0] == '$') ? expr + 1 : expr;
#define CHECK_REG(n) if (strcmp(re, #n) == 0) { \
        char b[64]; snprintf(b, sizeof(b), "0x%llx (%llu)", regs.n, regs.n); \
        *out = vd_xstrdup(b); return VD_OK; }
        CHECK_REG(rax); CHECK_REG(rbx); CHECK_REG(rcx); CHECK_REG(rdx);
        CHECK_REG(rsi); CHECK_REG(rdi); CHECK_REG(rbp); CHECK_REG(rsp);
        CHECK_REG(rip); CHECK_REG(r8); CHECK_REG(r9); CHECK_REG(r10);
        CHECK_REG(r11); CHECK_REG(r12); CHECK_REG(r13); CHECK_REG(r14);
        CHECK_REG(r15);
#undef CHECK_REG
    }

    /* 3. 当前栈帧的局部变量/参数（DWARF location 求值） */
    char *var = NULL;
    if (vd_eval_variable((vd_debugger_t *)dbg, expr, &var) == VD_OK && var) {
        *out = var;
        return VD_OK;
    }

    /* 4. 符号地址 */
    unsigned long sym = vd_sym_lookup(dbg, expr);
    if (sym) {
        char buf[128];
        snprintf(buf, sizeof(buf), "0x%lx <%s>", sym, expr);
        *out = vd_xstrdup(buf);
        return VD_OK;
    }

    /* 5. C 风格表达式：算术/比较/逻辑，复用条件断点解析引擎 */
    double num = 0.0;
    if (vd_eval_number((vd_debugger_t *)dbg, expr, &num) == 0) {
        char buf[128];
        if (num == floor(num) && num >= (double)LLONG_MIN &&
            num <= (double)LLONG_MAX)
            snprintf(buf, sizeof(buf), "%lld", (long long)num);
        else
            snprintf(buf, sizeof(buf), "%g", num);
        *out = vd_xstrdup(buf);
        return VD_OK;
    }

    *out = vd_xstrdup("<无法求值：不是寄存器/局部变量/符号/常量/表达式>");
    return VD_ERR_NOTFOUND;
}

/* ------------------------------------------------------------------ */
/* 工具 API                                                            */
/* ------------------------------------------------------------------ */

void vd_free(void *ptr) { free(ptr); }
const char *vd_version(void) { return VD_VERSION; }

/* ------------------------------------------------------------------ */
/* 线程 API                                                            */
/* ------------------------------------------------------------------ */

vd_status_t vd_list_threads(vd_debugger_t *dbg, vd_thread_info_t **out, int *count)
{
    if (!out || !count) return VD_ERR_INVAL;
    *out = NULL;
    *count = 0;
    if (!dbg || dbg->thread_count <= 0) return VD_OK;

    size_t n = (size_t)dbg->thread_count;
    vd_thread_info_t *arr = vd_xmalloc(sizeof(*arr) * n);
    memset(arr, 0, sizeof(*arr) * n);

    /* 逐个线程读取现场：临时把 pid 指向目标线程，读完恢复 */
    long long save_pid = dbg->pid;
    int save_idx = dbg->cur_thread;

    for (int i = 0; i < dbg->thread_count; ++i) {
        vd_thread_t *t = &dbg->threads[i];
        vd_thread_info_t *info = &arr[i];
        info->number = i + 1;
        info->tid = (unsigned long long)t->tid;
        info->current = (i == dbg->cur_thread) ? 1 : 0;
        info->stopped = t->stopped;
        if (!t->stopped) continue;          /* 运行中的线程没有可靠的现场 */

        dbg->pid = t->tid;
        vd_regs_t regs;
        if (vd_get_regs(dbg, &regs) != VD_OK) continue;
        info->pc = regs.rip;
        vd_addr_to_func(dbg, regs.rip, info->func, sizeof(info->func));
        vd_addr_to_line(dbg, regs.rip, info->file, sizeof(info->file), &info->line);
    }

    dbg->pid = save_pid;
    dbg->cur_thread = save_idx;

    *out = arr;
    *count = dbg->thread_count;
    return VD_OK;
}

void vd_threads_free(vd_thread_info_t *threads, int count)
{
    (void)count;
    free(threads);
}

vd_status_t vd_select_thread(vd_debugger_t *dbg, int number)
{
    if (!dbg) return VD_ERR_INVAL;
    if (!dbg->running) return VD_ERR_STATE;
    return (vd_thread_select(dbg, number) == 0) ? VD_OK : VD_ERR_INVAL;
}

int vd_current_thread(const vd_debugger_t *dbg)
{
    if (!dbg || dbg->thread_count <= 0) return 0;
    return dbg->cur_thread + 1;
}
