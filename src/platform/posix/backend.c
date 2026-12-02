/*
 * backend.c - POSIX（Linux / Termux / Android）ptrace 调试后端
 *
 * 完全基于 Linux ptrace，不依赖 gdb。实现 veridoc.h 声明的进程控制、
 * 寄存器与内存访问 API；断点管理复用公共层。
 */
#include "internal.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* 平台内存字读写（供公共断点层使用）                                  */
/* ------------------------------------------------------------------ */

int vd_platform_read_word(const vd_debugger_t *dbg, unsigned long long addr,
                          unsigned long long *word)
{
    if (!dbg || !word) return -1;
    errno = 0;
    long w = ptrace(PTRACE_PEEKTEXT, (pid_t)dbg->pid,
                    (void *)(unsigned long)addr, NULL);
    if (w == -1 && errno) return -1;
    *word = (unsigned long long)(unsigned long)w;
    return 0;
}

int vd_platform_write_word(const vd_debugger_t *dbg, unsigned long long addr,
                           unsigned long long word)
{
    if (!dbg) return -1;
    return ptrace(PTRACE_POKETEXT, (pid_t)dbg->pid,
                  (void *)(unsigned long)addr,
                  (void *)(unsigned long)word) < 0 ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* 硬件监视点：x86 调试寄存器 DR0-DR3 / DR6 / DR7                       */
/* ------------------------------------------------------------------ */

static int poke_ureg(pid_t pid, size_t off, unsigned long long val)
{
    return ptrace(PTRACE_POKEUSER, pid, (void *)off, (void *)val) < 0 ? -1 : 0;
}

static unsigned long long peek_ureg(pid_t pid, size_t off)
{
    errno = 0;
    long v = ptrace(PTRACE_PEEKUSER, pid, (void *)off, NULL);
    if (v == -1 && errno) return 0;
    return (unsigned long long)(unsigned long)v;
}

int vd_platform_set_debug_reg(const vd_debugger_t *dbg, int dr,
                              unsigned long long addr, unsigned long size, int type)
{
    if (!dbg || dr < 0 || dr > 3 || dbg->pid <= 0) return -1;
    pid_t pid = (pid_t)dbg->pid;

    /* R/W: 01 = 写断点, 11 = 读写（x86 无纯读断点）
     * LEN: 00=1B, 01=2B, 11=4B, 10=8B */
    int rw = (type == 0) ? 1 : 3;
    int len = (size == 2) ? 1 : (size == 8) ? 2 : (size == 4) ? 3 : 0;

    unsigned long long dr6 = peek_ureg(pid, offsetof(struct user, u_debugreg[6]));
    poke_ureg(pid, offsetof(struct user, u_debugreg[6]), dr6 & ~0xfULL);

    unsigned long long dr7 = peek_ureg(pid, offsetof(struct user, u_debugreg[7]));
    dr7 &= ~(3ULL << (16 + 2 * dr));
    dr7 &= ~(3ULL << (18 + 2 * dr));
    dr7 |= ((unsigned long long)rw << (16 + 2 * dr)) |
           ((unsigned long long)len << (18 + 2 * dr));
    dr7 &= ~(1ULL << (2 * dr));       /* Ln: 本地启用 */
    dr7 &= ~(1ULL << (2 * dr + 1));   /* Gn: 全局禁用 */
    dr7 |= 1ULL << (2 * dr);

    if (poke_ureg(pid, offsetof(struct user, u_debugreg[dr]), addr) != 0) return -1;
    return poke_ureg(pid, offsetof(struct user, u_debugreg[7]), dr7);
}

int vd_platform_clear_debug_reg(const vd_debugger_t *dbg, int dr)
{
    if (!dbg || dr < 0 || dr > 3 || dbg->pid <= 0) return -1;
    pid_t pid = (pid_t)dbg->pid;

    unsigned long long dr7 = peek_ureg(pid, offsetof(struct user, u_debugreg[7]));
    dr7 &= ~(3ULL << (16 + 2 * dr));
    dr7 &= ~(3ULL << (18 + 2 * dr));
    dr7 &= ~(1ULL << (2 * dr));
    dr7 &= ~(1ULL << (2 * dr + 1));
    poke_ureg(pid, offsetof(struct user, u_debugreg[7]), dr7);
    return poke_ureg(pid, offsetof(struct user, u_debugreg[dr]), 0);
}

int vd_platform_debug_hit_mask(const vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return 0;
    pid_t pid = (pid_t)dbg->pid;
    size_t off = offsetof(struct user, u_debugreg[6]);
    unsigned long long dr6 = peek_ureg(pid, off);
    int mask = (int)(dr6 & 0xf);
    if (mask) poke_ureg(pid, off, dr6 & ~0xfULL);
    return mask;
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

vd_debugger_t *vd_create(void)
{
    vd_debugger_t *dbg = vd_xmalloc(sizeof(*dbg));
    memset(dbg, 0, sizeof(*dbg));
    dbg->pid = -1;
    dbg->main_pid = -1;
    vd_thread_common_init(dbg);
    vd_bp_common_init(dbg);
    vd_watch_common_init(dbg);
    vd_catch_common_init(dbg);
    return dbg;
}

void vd_destroy(vd_debugger_t *dbg)
{
    if (!dbg) return;
    if (dbg->running && dbg->pid > 0) {
        /* attach 来的进程属于用户，调试器退出时只放手，不杀。 */
        if (dbg->attached) vd_detach(dbg);
        else vd_kill(dbg);
    }

    for (int i = 0; i < dbg->argc; ++i) free(dbg->args[i]);
    free(dbg->args);

    vd_thread_common_free(dbg);
    vd_watch_clear_all(dbg);
    vd_catch_common_free(dbg);
    vd_bp_common_free(dbg);
    vd_sym_free(dbg);
    vd_lines_free(dbg);
    vd_vars_free(dbg);
    free(dbg->list_file);
    free(dbg->path);
    free(dbg);
}

vd_status_t vd_load(vd_debugger_t *dbg, const char *path)
{
    if (!dbg || !path) return VD_ERR_INVAL;

    /* 进程已退出（或已销毁）后重新 load：清掉上一轮的线程表，否则主线程
       无法以编号 1 重新入表，后续 thread / info threads 全部错乱。 */
    if (!dbg->running) {
        vd_thread_common_free(dbg);
        dbg->pid = -1;
        dbg->cur_thread = -1;
        dbg->stop_signal = 0;
    }

    free(dbg->path);
    dbg->path = vd_path_absolute(path);

    if (access(dbg->path, R_OK) != 0) {
        fprintf(stderr, "veridoc: 无法读取可执行文件: %s (%s)\n",
                path, strerror(errno));
        return VD_ERR_SYSCALL;
    }

    vd_sym_free(dbg);
    vd_lines_free(dbg);
    vd_vars_free(dbg);
    dbg->initialized = 0;

    if (vd_sym_load(dbg) != 0) fprintf(stderr, "veridoc: 警告: 无法解析符号表\n");
    if (vd_lines_load(dbg) != 0)
        fprintf(stderr, "veridoc: 警告: 未找到 DWARF 调试信息，源码级功能受限\n");
    if (vd_vars_load(dbg) != 0)
        fprintf(stderr, "veridoc: 警告: 无法加载 DWARF 变量信息，print 局部变量受限\n");

    dbg->initialized = 1;
    return VD_OK;
}

vd_status_t vd_set_args(vd_debugger_t *dbg, char *const argv[])
{
    if (!dbg) return VD_ERR_INVAL;
    for (int i = 0; i < dbg->argc; ++i) free(dbg->args[i]);
    free(dbg->args);
    dbg->args = NULL;
    dbg->argc = 0;
    if (!argv || !argv[0]) return VD_OK;

    dbg->argc = 1;
    while (argv[dbg->argc]) ++dbg->argc;
    dbg->args = vd_xmalloc(sizeof(char *) * (dbg->argc + 1));
    dbg->args[0] = vd_xstrdup(dbg->path ? dbg->path : argv[0]);
    for (int i = 1; i < dbg->argc; ++i) dbg->args[i] = vd_xstrdup(argv[i]);
    dbg->args[dbg->argc] = NULL;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 进程控制                                                            */
/* ------------------------------------------------------------------ */

vd_status_t vd_run(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->initialized || !dbg->path) return VD_ERR_STATE;

    pid_t pid = fork();
    if (pid < 0) return VD_ERR_SYSCALL;

    if (pid == 0) {
        ptrace(PTRACE_TRACEME, 0, NULL, NULL);
        raise(SIGSTOP);
        char *const default_argv[] = { dbg->path, NULL };
        char *const *av = dbg->args ? dbg->args : default_argv;
        execv(dbg->path, av);
        perror("veridoc: execv 失败");
        _exit(127);
    }

    dbg->pid = pid;
    dbg->main_pid = pid;
    dbg->running = 1;
    vd_frame_reset(dbg);

    /* 线程表：主线程先入表 */
    vd_thread_common_init(dbg);
    int ti = vd_thread_add(dbg, pid);
    if (ti >= 0) {
        dbg->threads[ti].started = 1;
        dbg->threads[ti].stopped = 1;
    }
    dbg->cur_thread = (ti >= 0) ? ti : -1;

    int status;
    if (waitpid(pid, &status, 0) < 0) { dbg->running = 0; return VD_ERR_SYSCALL; }
    if (!WIFSTOPPED(status)) { dbg->running = 0; return VD_ERR_STATE; }

    /* 让 clone 出的新线程也被跟踪，并在退出时收到事件 */
    unsigned long opts = (unsigned long)(PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXIT);
#ifdef PTRACE_O_EXITKILL
    if (ptrace(PTRACE_SETOPTIONS, pid, NULL,
               (void *)(opts | (unsigned long)PTRACE_O_EXITKILL)) < 0) {
        opts &= ~(unsigned long)PTRACE_O_EXITKILL;
        ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)opts);
    }
#else
    ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)opts);
#endif

    if (ptrace(PTRACE_CONT, pid, NULL, NULL) < 0) return VD_ERR_SYSCALL;
    if (vd_wait(dbg) < 0) return VD_ERR_SYSCALL;

    /* 进程已 exec：计算 PIE 基址并激活断点。
       非 PIE（ET_EXEC）的符号与 DWARF 地址就是绝对地址，基址取 0，
       否则断点会被算到 ld.so / 栈等映射区里去。 */
    dbg->load_base = dbg->elf_pie ? vd_get_load_base(pid, dbg->path) : 0;
    vd_bp_activate_all(dbg);
    return VD_OK;
}

/* attach 一个已在运行的多线程进程时，把 /proc/pid/task 下的线程一并纳入 */
static void attach_existing_threads(vd_debugger_t *dbg, pid_t pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/task", (int)pid);
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        pid_t t = (pid_t)atoi(e->d_name);
        if (t == pid) continue;
        if (ptrace(PTRACE_ATTACH, t, NULL, NULL) != 0) continue;
        int st;
        if (waitpid(t, &st, __WALL) > 0 && WIFSTOPPED(st)) {
            int i = vd_thread_add(dbg, (long long)t);
            if (i >= 0) { dbg->threads[i].stopped = 1; dbg->threads[i].started = 1; }
        }
    }
    closedir(d);
}

vd_status_t vd_attach(vd_debugger_t *dbg, pid_t pid)
{
    if (!dbg || pid <= 0) return VD_ERR_INVAL;
    if (dbg->running) return VD_ERR_STATE;

    if (ptrace(PTRACE_ATTACH, pid, NULL, NULL) < 0) return VD_ERR_SYSCALL;

    /* PTRACE_ATTACH 会让目标进入组停止并投递一个 SIGSTOP。这里必须自己
       waitpid，不能走 vd_wait——vd_wait 把 SIGSTOP 当作"冻结残留"吞掉后
       继续运行，attach 就会卡在等待一个永远不会到来的停止事件。 */
    int st = 0;
    if (waitpid(pid, &st, __WALL) < 0 || !WIFSTOPPED(st)) {
        ptrace(PTRACE_DETACH, pid, NULL, NULL);
        return VD_ERR_SYSCALL;
    }
    int stop_sig = WSTOPSIG(st);

    dbg->pid = pid;
    dbg->main_pid = pid;
    dbg->attached = 1;
    dbg->running = 1;
    dbg->stop_signal = stop_sig;

    vd_thread_common_init(dbg);
    int ti = vd_thread_add(dbg, (long long)pid);
    if (ti >= 0) {
        dbg->threads[ti].started = 1;
        dbg->threads[ti].stopped = 1;
        dbg->threads[ti].stop_signal = stop_sig;
    }
    dbg->cur_thread = (ti >= 0) ? ti : -1;

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) == VD_OK) dbg->stop_addr = regs.rip;

    unsigned long opts = (unsigned long)(PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXIT);
    ptrace(PTRACE_SETOPTIONS, pid, NULL, (void *)opts);
    attach_existing_threads(dbg, pid);

    /* PIE 目标必须算运行时基址，否则符号表里的偏移（如 main = 0x1149）
       会被当成绝对地址用——debug/break 指过去就是一段无关内存。
       非 PIE（ET_EXEC）的符号本身就是绝对地址，基址保持 0。 */
    dbg->load_base = dbg->elf_pie ? vd_get_load_base(pid, dbg->path) : 0;

    return VD_OK;
}

/*
 * 解除附加：撤掉所有软件断点的 INT3，再逐线程 PTRACE_DETACH。
 *
 * 两个细节：
 *   - 必须先把断点原字节写回去，否则进程恢复运行后执行到 0xCC 会收到
 *     自己没设过的 SIGTRAP；
 *   - 若焦点线程正停在某个断点上（rip = bp_addr + 1），要先把它退回
 *     bp_addr，否则恢复执行会跳过断点处的那条指令。
 *     这里依赖调用方已经处理过"断点处单步越过"，所以只做原字节恢复。
 */
vd_status_t vd_detach(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    vd_bp_disable_all(dbg);

    for (int i = 0; i < dbg->thread_count; ++i) {
        vd_thread_t *t = &dbg->threads[i];
        if (!t->stopped) continue;
        ptrace(PTRACE_DETACH, (pid_t)t->tid, NULL, NULL);
        t->stopped = 0;
        t->stop_signal = 0;
    }

    dbg->running = 0;
    dbg->attached = 0;
    vd_thread_common_free(dbg);
    return VD_OK;
}

/*
 * 暂停除 keep 之外仍在运行的线程。进入单步/读寄存器前调用，避免其它线程
 * 在观察窗口内继续改写内存。最多等待约 500ms，超时则保留其运行状态。
 *
 * SIGSTOP 只用来"冻结"，绝不原样转发给目标线程——那会形成作业控制式
 * 组停止，之后继续时 SIGSTOP 会在各线程间反复上报，表现为"继续后总是
 * 停在同一处"。冻结成功后队列里只留下它的陷阱报告，由 vd_wait /
 * wait_focus 识别并吞掉。
 */
static void stop_other_threads(vd_debugger_t *dbg, long long keep)
{
    for (int i = 0; i < dbg->thread_count; ++i) {
        vd_thread_t *t = &dbg->threads[i];
        if (t->tid == keep || t->stopped) continue;
        if (kill((pid_t)t->tid, SIGSTOP) < 0) continue;

        int spins = 0;
        for (;;) {
            int st;
            pid_t r = waitpid((pid_t)t->tid, &st, __WALL | WNOHANG);
            if (r == 0) {
                if (++spins > 500) break;              /* 约 500ms 后放弃 */
                struct timespec ts = { 0, 1000000 };   /* 1ms */
                nanosleep(&ts, NULL);
                continue;
            }
            if (r < 0) break;
            if (WIFEXITED(st) || WIFSIGNALED(st)) {
                long long tid = t->tid;
                vd_thread_remove(dbg, tid);
                break;
            }
            if (!WIFSTOPPED(st)) break;
            int sg = WSTOPSIG(st);
            if (sg == SIGSTOP) { t->stopped = 1; t->stop_signal = 0; break; }
            if (sg == SIGTRAP) {                        /* 其它线程也命中断点：一并停住 */
                t->stopped = 1;
                t->stop_signal = SIGTRAP;
                break;
            }
            ptrace(PTRACE_CONT, (pid_t)t->tid, NULL, NULL);
        }
    }
}

int vd_wait(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return VD_ERR_STATE;

    int stop_budget = 8;   /* 单次等待中最多吞掉的内部 SIGSTOP 数 */
    for (;;) {
        int status;
        pid_t tid;
        /* __WALL: 同时接收子进程与 clone 出的线程 */
        do { tid = waitpid(-1, &status, __WALL); } while (tid < 0 && errno == EINTR);
        if (tid < 0) { dbg->running = 0; return VD_ERR_SYSCALL; }

        int ti = vd_thread_find(dbg, (long long)tid);

        /* 线程结束：从表里移除；全部结束才算进程退出 */
        if (WIFEXITED(status) || WIFSIGNALED(status)) {
            if (ti < 0) continue;
            vd_thread_remove(dbg, (long long)tid);
            if (dbg->thread_count == 0) {
                dbg->running = 0;
                dbg->stop_signal = 0;
                return 0;
            }
            continue;
        }
        if (!WIFSTOPPED(status)) return VD_ERR_STATE;

        int sig = WSTOPSIG(status);

        /* 新线程首次出现（clone）：入表并放行它的启动 SIGSTOP */
        if (ti < 0) {
            ti = vd_thread_add(dbg, (long long)tid);
            if (ti >= 0) {
                dbg->threads[ti].started = 1;
                dbg->threads[ti].stopped = 0;
            }
            ptrace(PTRACE_CONT, tid, NULL, NULL);
            continue;
        }

        /* ptrace 结构事件：clone / exit，记录后放行，不打扰用户 */
        if (sig == SIGTRAP) {
            int ev = (status >> 16) & 0xff;
            if (ev == PTRACE_EVENT_EXIT) {
                ptrace(PTRACE_CONT, tid, NULL, NULL);
                continue;
            }
            if (ev == PTRACE_EVENT_CLONE) {
                unsigned long new_tid = 0;
                ptrace(PTRACE_GETEVENTMSG, tid, NULL, &new_tid);
                if (new_tid) vd_thread_add(dbg, (long long)new_tid);
                ptrace(PTRACE_CONT, tid, NULL, NULL);
                continue;
            }
        }

        /* 新线程的首次启动停止（clone 后的 SIGSTOP/SIGTRAP）：放行，不打扰用户 */
        if (!dbg->threads[ti].started) {
            dbg->threads[ti].started = 1;
            dbg->threads[ti].stopped = 0;
            ptrace(PTRACE_CONT, tid, NULL, NULL);
            continue;
        }

        /* 内部冻结产生的 SIGSTOP 可能在之后才上报；它不是用户可见的停止，
           记下该线程已停并继续等待真正的事件。焦点线程上的残留则直接放行。 */
        if (sig == SIGSTOP && --stop_budget > 0) {
            if ((long long)tid == dbg->pid) {
                ptrace(PTRACE_CONT, tid, NULL, NULL);
            } else {
                dbg->threads[ti].stopped = 1;
                dbg->threads[ti].stop_signal = 0;
            }
            continue;
        }

        /* all-stop：先冻结其余线程，再处理本次停止。
           若顺序反过来，恢复断点原字节的窗口期内其它线程会直接跑过断点。 */
        stop_other_threads(dbg, (long long)tid);

        /* 普通停止：把焦点切到该线程（谁命中谁成为当前线程） */
        dbg->pid = (long long)tid;
        dbg->cur_thread = ti;
        dbg->threads[ti].stopped = 1;
        dbg->threads[ti].stop_signal = sig;
        dbg->stop_signal = sig;
        dbg->catch_hit_signal = 0;
        dbg->signal_reported = 0;
        vd_frame_reset(dbg);   /* 焦点换了线程，旧栈帧缓存必须失效 */

        vd_regs_t regs;
        if (vd_get_regs(dbg, &regs) == VD_OK) {
            dbg->stop_addr = regs.rip;
            if (ti >= 0 && ti < dbg->thread_count)
                dbg->threads[ti].stop_addr = regs.rip;
        }

        /* 信号捕获点：非 SIGTRAP 信号若被显式捕获，停下并记录现场。
           SIGTRAP 由软件断点 / 单步机制专用，不走捕获点路径。 */
        if (dbg->stop_signal != SIGTRAP &&
            vd_catch_common_has(dbg, dbg->stop_signal)) {
            vd_catch_common_hit(dbg, dbg->stop_signal);
            dbg->catch_hit_signal = dbg->stop_signal;
            vd_frame_reset(dbg);
            return dbg->stop_signal;
        }

        /* 非捕获的普通信号：按"信号陷阱"语义只上报一次，继续时再交还给
           程序（有处理器则进入处理器，无处理器则按默认动作）。 */
        if (dbg->stop_signal != SIGTRAP && dbg->stop_signal != SIGSTOP &&
            dbg->stop_signal != SIGCONT) {
            dbg->signal_reported = 1;
            vd_frame_reset(dbg);
            return dbg->stop_signal;
        }

        /* 数据断点命中：DR6 的 B0-B3 标记对应调试寄存器 */
        if (dbg->stop_signal == SIGTRAP) {
            int mask = vd_platform_debug_hit_mask(dbg);
            if (mask) {
                for (int d = 0; d < 4; ++d) {
                    if (mask & (1 << d)) {
                        vd_watchpoint_t *w = vd_watch_common_find_by_dr(dbg, d);
                        if (w) ++w->hit_count;
                    }
                }
                vd_frame_reset(dbg);
                return dbg->stop_signal;
            }
        }

        vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, dbg->stop_addr - 1);
        if (!bp || dbg->stop_signal != SIGTRAP) return dbg->stop_signal;

        bp->hit_count++;
        vd_bp_restore_byte(dbg, bp);
        regs.rip = bp->addr;
        ptrace(PTRACE_SETREGS, (pid_t)dbg->pid, NULL, &regs);
        dbg->stop_addr = bp->addr;

        int skip = 0;
        /* ignore：先于条件求值。gdb 的语义是"接下来 N 次命中不报告"，
           所以条件也一并跳过——否则 ignore 与 condition 同时设置时，
           用户看到的是条件判定结果，而 ignore 形同虚设。 */
        if (bp->ignore_count > 0) {
            bp->ignore_count--;
            skip = 1;
        }
        if (!skip && bp->condition && *bp->condition) {
            /* 用命中处的实时寄存器求值：清掉可能残留的选帧上下文 */
            vd_frame_reset(dbg);
            int truth = 0;
            if (vd_eval_condition(dbg, bp->condition, &truth) == 0 && !truth)
                skip = 1;               /* 条件不成立 */
            vd_frame_reset(dbg);
        }
        /* until 进行中：跳过当前行断点的重复命中，直到到达目标行 */
        if (!skip && dbg->until_skip_addr && bp->addr == dbg->until_skip_addr)
            skip = 1;

        if (skip) {
            /* 单步越过当前指令，重新布断点后继续运行 */
            if (ptrace(PTRACE_SINGLESTEP, (pid_t)dbg->pid, NULL, NULL) < 0) {
                dbg->running = 0;
                return VD_ERR_SYSCALL;
            }
            for (;;) {
                int st2;
                pid_t r2;
                do { r2 = waitpid((pid_t)dbg->pid, &st2, 0); }
                while (r2 < 0 && errno == EINTR);
                if (r2 < 0) { dbg->running = 0; return VD_ERR_SYSCALL; }
                if (WIFEXITED(st2) || WIFSIGNALED(st2)) {
                    dbg->running = 0; dbg->stop_signal = 0; return 0;
                }
                if (!WIFSTOPPED(st2)) return VD_ERR_STATE;
                if (WSTOPSIG(st2) == SIGTRAP) break;  /* 单步完成 */
                /* 单步期间收到其它信号：原样转发后继续等待 */
                ptrace(PTRACE_CONT, (pid_t)dbg->pid, NULL,
                       (void *)(long)WSTOPSIG(st2));
            }
            vd_bp_insert_byte(dbg, bp);
            if (ptrace(PTRACE_CONT, (pid_t)dbg->pid, NULL, NULL) < 0) {
                dbg->running = 0;
                return VD_ERR_SYSCALL;
            }
            continue;
        }

        /* 一次性断点（tbreak / until）：命中后从表中删除。
           此时字节已恢复、RIP 已回退，删除仅移除条目，不再动内存。 */
        if (bp->temporary) {
            int idx = (int)(bp - dbg->bps) + 1;   /* 1 起编号 */
            vd_bp_common_remove(dbg, idx);
        }
        /* 已停在某个断点，until 的跳过语义结束 */
        dbg->until_skip_addr = 0;
        return dbg->stop_signal;
    }
}

/*
 * 等待焦点线程完成一次内部停顿（单步陷阱 / 临时断点），只等待焦点线程。
 *
 * 冻结其它线程时投递的 SIGSTOP 随时可能上报；如果用 waitpid(-1) 等待，
 * 单步会被别的线程的停止打断：断点原字节还没执行完就重新插入，焦点线程
 * 随后再次命中断点，表现为同一次命中被上报两次。其余线程的事件仍留在
 * 内核队列中，由下一次 vd_wait 正常处理（内部的 SIGSTOP 在那里被吞掉）。
 */
static int wait_focus(vd_debugger_t *dbg, int singlestep)
{
    long long focus = dbg->pid;
    for (int guard = 0; guard < 64; ++guard) {
        int st;
        pid_t r;
        do { r = waitpid((pid_t)focus, &st, __WALL); } while (r < 0 && errno == EINTR);
        if (r < 0) { dbg->running = 0; return -1; }
        if (WIFEXITED(st) || WIFSIGNALED(st)) {
            vd_thread_remove(dbg, focus);
            dbg->running = 0;
            dbg->stop_signal = 0;
            return -1;
        }
        if (!WIFSTOPPED(st)) continue;

        int sig = WSTOPSIG(st);
        if (((st >> 16) & 0xff) == PTRACE_EVENT_EXIT) {
            ptrace(PTRACE_CONT, (pid_t)focus, NULL, NULL);
            continue;
        }
        if (sig == SIGTRAP) { dbg->stop_signal = SIGTRAP; return 0; }
        if (sig == SIGSTOP) {
            /* 组停止残留：重新发起刚才的操作 */
            ptrace(singlestep ? PTRACE_SINGLESTEP : PTRACE_CONT,
                   (pid_t)focus, NULL, NULL);
            continue;
        }
        /* 真正的信号（如 SIGSEGV）：如实上报，焦点线程保持停止。 */
        dbg->stop_signal = sig;
        return 0;
    }
    return -1;
}

/*
 * 在目标进程里调用一个函数。
 *
 * 手法（与 gdb 的 `call` 同源，这里做最小实现）：
 *   1. 记下当前 rip / rsp / rbp；
 *   2. 在栈顶下方留出一小段"调用区"，按 SysV 要求把 rsp 对齐到 16 字节；
 *   3. 参数按 rdi/rsi/rdx/rcx 填入，返回地址写成 0（调用结束时若真的
 *      执行到它，会触发 SIGSEGV，由调用方当作"函数没有正常返回"处理）；
 *   4. rip 指向目标函数后 PTRACE_CONT，等待 SIGTRAP 或异常停下；
 *   5. 取 rax 作为返回值，恢复寄存器现场。
 *
 * 调用目标函数时临时关闭单步标志，避免被单步打断。
 */


/* 裸续跑：不做"先越过断点"那套处理，直接 PTRACE_CONT 到遇到 SIGTRAP。
 *
 * 注入流程需要它：我们刚刚手工把 rip 指到自己的桩代码上，此时
 * vd_continue 会看到"rip 处有断点"并把 rip 又改回去，桩就白写了。
 * 这里只放行焦点线程，等它自己跑到 int3 停下。 */
vd_status_t vd_inject_continue(vd_debugger_t *dbg, unsigned long long *out_rax)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    if (ptrace(PTRACE_CONT, (pid_t)dbg->pid, NULL, NULL) < 0) return VD_ERR_SYSCALL;

    vd_thread_t *t = vd_thread_current(dbg);
    if (t) t->stopped = 0;

    int rc = wait_focus(dbg, 0);
    if (rc != 0) return VD_ERR_SYSCALL;

    if (out_rax) {
        vd_regs_t r;
        if (vd_get_regs(dbg, &r) == VD_OK) *out_rax = r.rax;
    }
    /* 把停下时的现场记进 dbg：注入流程需要知道桩是"跑完了"还是"崩了"，
       崩溃时 stop_signal 是真实信号（如 SIGSEGV），stop_addr 是崩溃指令地址。
       这里不能走 vd_continue 那条路，所以得自己补上。 */
    {
        vd_regs_t r;
        if (vd_get_regs(dbg, &r) == VD_OK) dbg->stop_addr = r.rip;
    }
    return VD_OK;
}

/*
 * 在目标进程里调用一个函数。
 *
 * 手法（与 gdb 的 `call` 同源，这里做最小实现）：
 *   1. 记下当前 rip / rsp / rbp；
 *   2. 在栈顶下方留出一小段"调用区"，按 SysV 要求把 rsp 对齐到 16 字节；
 *   3. 参数按 rdi/rsi/rdx/rcx 填入，返回地址写成 0（调用结束时若真的
 *      执行到它，会触发 SIGSEGV，由调用方当作"函数没有正常返回"处理）；
 *   4. rip 指向目标函数后 PTRACE_CONT，等待 SIGTRAP 或异常停下；
 *   5. 取 rax 作为返回值，恢复寄存器现场。
 *
 * 调用目标函数时临时关闭单步标志，避免被单步打断。
 */
vd_status_t vd_call(vd_debugger_t *dbg, unsigned long long addr,
                    unsigned long long *ret, int nargs,
                    unsigned long long a1, unsigned long long a2,
                    unsigned long long a3, unsigned long long a4)
{
    if (!dbg || !dbg->running || addr == 0) return VD_ERR_INVAL;
    if (nargs > 4) return VD_ERR_NOTSUP;

    /* 在手边的一块内存里搭一个"调用桩"，和注入用的是同一套手法：
     *
     *   mov rdi/rsi/rdx/rcx, 参数
     *   mov rax, <目标函数>
     *   sub rsp, 8          ; 让 call 之后栈对齐到 SysV 要求
     *   call rax
     *   mov [结果槽], rax
     *   int3
     *
     * 早先的版本靠"把返回地址写成 0，函数 ret 之后跳到 0 触发 SIGSEGV"
     * 来判断返回——这在真实程序里不可靠（rip=0 也可能被别的路径撞上），
     * 而且根本区分不出"正常返回"和"崩在半路"。改用 int3 收尾，
     * 撞到 SIGTRAP 才算成功，其余一律当失败。
     *
     * 桩和数据都放目标进程的**原栈下方**：这里不需要申请新页，
     * 而且 SysV 的红区（128 字节）之下本来就是可用的栈空间。
     * 真要用得多，拨 4KB 足够——这个桩只有几十字节。 */
    vd_regs_t saved;
    if (vd_get_regs(dbg, &saved) != VD_OK) return VD_ERR_SYSCALL;

    /* 用和注入同一套方法在目标里要一块可执行内存（远程 mmap / VirtualAllocEx）。
       早先想借目标原栈：栈向下长，saved.rsp 下方那一段未必已经映射，
       更未必可执行——x86-64 的栈页是 RW 没有 X，桩写上去也跑不了，
       现象是"rip 改成桩地址了，但一步都没执行"，极容易误判。 */
    const size_t area_bytes = 0x1000;
    unsigned long long area = vd_inject_alloc(dbg, area_bytes);
    if (!area) return VD_ERR_NOMEM;

    unsigned char buf[256];
    memset(buf, 0x90, sizeof(buf));         /* nop 填充 */
    unsigned char *w = buf;

    /* 参数寄存器（SysV：rdi rsi rdx rcx） */
    w = vd_emit_mov_imm64(w, 7, a1);
    w = vd_emit_mov_imm64(w, 6, a2);
    w = vd_emit_mov_imm64(w, 2, a3);
    w = vd_emit_mov_imm64(w, 1, a4);

    w = vd_emit_mov_imm64(w, 0, addr);         /* mov rax, 目标函数 */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xEC; *w++ = 0x08;   /* sub rsp, 8  */
    *w++ = 0xFF; *w++ = 0xD0;                             /* call rax    */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xC4; *w++ = 0x08;   /* add rsp, 8  */

    w = vd_emit_mov_imm64(w, 2, area + 0x800);               /* mov rdx, 结果槽 */
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x02;                /* mov [rdx], rax */
    *w++ = 0xCC;                                          /* int3          */

    if (vd_write_mem(dbg, area, buf, sizeof(buf)) != VD_OK) {
        vd_inject_free(dbg, area, area_bytes);
        return VD_ERR_SYSCALL;
    }

    vd_regs_t regs = saved;
    regs.rip = area;
    /* 栈顶放在桩区之后，向下生长，和桩区不重叠 */
    regs.rsp = (area + 0x700) & ~0xFULL;
    regs.rbp = 0;

    if (vd_set_regs(dbg, &regs) != VD_OK) {
        vd_inject_free(dbg, area, area_bytes);
        return VD_ERR_SYSCALL;
    }

    unsigned long long rax = 0;
    vd_status_t rc = vd_inject_continue(dbg, &rax);
    int sig = (int)dbg->stop_signal;

    unsigned long long result = 0;
    vd_read_mem(dbg, area + 0x800, &result, sizeof(result));

    /* 恢复现场 */
    vd_set_regs(dbg, &saved);
    dbg->stop_signal = 0;
    dbg->stop_addr = saved.rip;
    vd_inject_free(dbg, area, area_bytes);

    if (rc != VD_OK || sig != 5 /* SIGTRAP */) return VD_ERR_SYSCALL;
    if (ret) *ret = result;
    return VD_OK;
}


static vd_status_t vd_step_internal(vd_debugger_t *dbg)
{
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, regs.rip);
    if (bp) vd_bp_restore_byte(dbg, bp);

    /* 单步只应观察焦点线程：先让其余线程停住 */
    stop_other_threads(dbg, dbg->pid);

    if (ptrace(PTRACE_SINGLESTEP, (pid_t)dbg->pid, NULL, NULL) < 0)
        return VD_ERR_SYSCALL;
    wait_focus(dbg, 1);
    if (bp) vd_bp_insert_byte(dbg, bp);
    return VD_OK;
}

vd_status_t vd_stepi(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);
    return vd_step_internal(dbg);
}

vd_status_t vd_nexti(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    unsigned long long word = 0;
    if (vd_platform_read_word(dbg, regs.rip, &word) != 0)
        return vd_step_internal(dbg);

    unsigned char op = word & 0xff;
    if (op == 0xe8 || op == 0x9a || op == 0xff) {
        /* call 指令：跳过整个调用 */
        unsigned long long next = regs.rip + (op == 0xe8 ? 5 : 2);
        unsigned long long word2;
        int have = (vd_platform_read_word(dbg, next, &word2) == 0);
        if (have) vd_platform_write_word(dbg, next, (word2 & ~0xffULL) | 0xccULL);

        stop_other_threads(dbg, dbg->pid);
        if (ptrace(PTRACE_CONT, (pid_t)dbg->pid, NULL, NULL) < 0)
            return VD_ERR_SYSCALL;
        wait_focus(dbg, 0);

        if (have) {
            unsigned long long w;
            if (vd_platform_read_word(dbg, next, &w) == 0)
                vd_platform_write_word(dbg, next, (w & ~0xffULL) | (word2 & 0xffULL));
            vd_regs_t r;
            if (vd_get_regs(dbg, &r) == VD_OK) {
                r.rip = next;
                ptrace(PTRACE_SETREGS, (pid_t)dbg->pid, NULL, &r);
                dbg->stop_addr = next;
            }
        }
    } else {
        return vd_step_internal(dbg);
    }
    return VD_OK;
}

vd_status_t vd_finish(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);
    int count = 0;
    vd_frame_t *frames = vd_backtrace(dbg, 2, &count);
    if (!frames || count < 1) { if (frames) vd_frames_free(frames, count); return VD_ERR_STATE; }
    unsigned long long ret_addr = frames[0].addr;
    vd_frames_free(frames, count);

    unsigned long long word;
    if (vd_platform_read_word(dbg, ret_addr, &word) != 0) return VD_ERR_SYSCALL;
    vd_platform_write_word(dbg, ret_addr, (word & ~0xffULL) | 0xccULL);

    stop_other_threads(dbg, dbg->pid);
    if (ptrace(PTRACE_CONT, (pid_t)dbg->pid, NULL, NULL) < 0)
        return VD_ERR_SYSCALL;
    wait_focus(dbg, 0);

    unsigned long long w;
    if (vd_platform_read_word(dbg, ret_addr, &w) == 0)
        vd_platform_write_word(dbg, ret_addr, (w & ~0xffULL) | (word & 0xffULL));
    vd_regs_t r;
    if (vd_get_regs(dbg, &r) == VD_OK) {
        r.rip = ret_addr;
        ptrace(PTRACE_SETREGS, (pid_t)dbg->pid, NULL, &r);
        dbg->stop_addr = ret_addr;
    }
    return VD_OK;
}

vd_status_t vd_continue(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);

    /* 焦点线程若停在断点上，先单步越过它 */
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) == VD_OK) {
        vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, regs.rip);
        if (bp) {
            vd_bp_restore_byte(dbg, bp);
            stop_other_threads(dbg, dbg->pid);
            if (ptrace(PTRACE_SINGLESTEP, (pid_t)dbg->pid, NULL, NULL) < 0)
                return VD_ERR_SYSCALL;
            wait_focus(dbg, 1);
            vd_bp_insert_byte(dbg, bp);
        }
    }

    /* 放行所有仍处于停止状态的线程 */
    for (int i = 0; i < dbg->thread_count; ++i) {
        vd_thread_t *t = &dbg->threads[i];
        if (!t->stopped) continue;

        /* 用户看到的信号停止：继续时把该信号交还给进程。
           已装处理器的信号（trap 阶段被丢弃）与用户显式选择放行的默认动作
           信号都在这里真正投递；其余内部停止一律以 0 继续。 */
        int deliver = 0;
        long long tid = t->tid;
        int sig = t->stop_signal;
        if (tid == dbg->pid && dbg->signal_reported && sig > 0) {
            int kind = vd_sig_is_handled((pid_t)tid, sig);
            if (kind == 1 || kind == 2 || dbg->catch_hit_signal == sig) deliver = sig;
        }

        if (deliver) dbg->pid = tid;   /* 焦点保持在投递信号的线程上 */
        if (ptrace(PTRACE_CONT, (pid_t)tid, NULL, (void *)(long)deliver) < 0) continue;
        if (deliver) dbg->signal_reported = 0;
        t->stopped = 0;
        t->stop_signal = 0;
    }

    vd_wait(dbg);
    return VD_OK;
}

vd_status_t vd_kill(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return VD_ERR_INVAL;
    long long main_pid = (dbg->main_pid > 0) ? dbg->main_pid : dbg->pid;

    /* SIGKILL 作用于整个线程组：一个信号结束所有线程 */
    kill((pid_t)main_pid, SIGKILL);

    if (dbg->running) {
        int spins = 0;
        while (dbg->thread_count > 0 && spins < 2000) {
            int st;
            pid_t r = waitpid(-1, &st, __WALL | WNOHANG);
            if (r > 0) {
                if (WIFEXITED(st) || WIFSIGNALED(st))
                    vd_thread_remove(dbg, (long long)r);
                else if (WIFSTOPPED(st))
                    ptrace(PTRACE_CONT, r, NULL, (void *)(long)SIGKILL);
                continue;
            }
            if (r < 0 && errno == ECHILD) break;
            struct timespec ts = { 0, 1000000 };
            nanosleep(&ts, NULL);
            ++spins;
        }
    }
    dbg->running = 0;
    dbg->pid = -1;
    dbg->main_pid = -1;
    vd_thread_common_init(dbg);
    vd_frame_reset(dbg);
    return VD_OK;
}

int vd_is_running(const vd_debugger_t *dbg) { return dbg ? dbg->running : 0; }
pid_t vd_pid(const vd_debugger_t *dbg) { return dbg ? (pid_t)dbg->pid : -1; }

/* ------------------------------------------------------------------ */
/* 寄存器                                                              */
/* ------------------------------------------------------------------ */

vd_status_t vd_get_regs(const vd_debugger_t *dbg, vd_regs_t *regs)
{
    if (!dbg || !regs || dbg->pid <= 0) return VD_ERR_INVAL;
    struct user_regs_struct r;
    if (ptrace(PTRACE_GETREGS, (pid_t)dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;

    regs->r15 = r.r15; regs->r14 = r.r14; regs->r13 = r.r13; regs->r12 = r.r12;
    regs->rbp = r.rbp; regs->rbx = r.rbx; regs->r11 = r.r11; regs->r10 = r.r10;
    regs->r9 = r.r9;  regs->r8 = r.r8;
    regs->rax = r.rax; regs->rcx = r.rcx; regs->rdx = r.rdx;
    regs->rsi = r.rsi; regs->rdi = r.rdi; regs->orig_rax = r.orig_rax;
    regs->rip = r.rip; regs->cs = r.cs; regs->eflags = r.eflags;
    regs->rsp = r.rsp; regs->ss = r.ss; regs->fs_base = r.fs_base;
    regs->gs_base = r.gs_base; regs->ds = r.ds; regs->es = r.es;
    regs->fs = r.fs;   regs->gs = r.gs;
    return VD_OK;
}

vd_status_t vd_set_regs(vd_debugger_t *dbg, const vd_regs_t *regs)
{
    if (!dbg || !regs || dbg->pid <= 0) return VD_ERR_INVAL;
    struct user_regs_struct r;
    if (ptrace(PTRACE_GETREGS, (pid_t)dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;

    r.r15 = regs->r15; r.r14 = regs->r14; r.r13 = regs->r13; r.r12 = regs->r12;
    r.rbp = regs->rbp; r.rbx = regs->rbx; r.r11 = regs->r11; r.r10 = regs->r10;
    r.r9  = regs->r9;  r.r8  = regs->r8;
    r.rax = regs->rax; r.rcx = regs->rcx; r.rdx = regs->rdx;
    r.rsi = regs->rsi; r.rdi = regs->rdi;
    r.rip = regs->rip; r.eflags = regs->eflags;
    r.rsp = regs->rsp;

    if (ptrace(PTRACE_SETREGS, (pid_t)dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;
    return VD_OK;
}

vd_status_t vd_set_reg(vd_debugger_t *dbg, const char *name, unsigned long long value)
{
    if (!dbg || !name || dbg->pid <= 0) return VD_ERR_INVAL;
    struct user_regs_struct r;
    if (ptrace(PTRACE_GETREGS, (pid_t)dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;

#define SET_REG(n) else if (strcmp(name, #n) == 0) r.n = value
    if (0) ;
    SET_REG(r15); SET_REG(r14); SET_REG(r13); SET_REG(r12);
    SET_REG(rbp); SET_REG(rbx); SET_REG(r11); SET_REG(r10);
    SET_REG(r9);  SET_REG(r8);  SET_REG(rax); SET_REG(rcx);
    SET_REG(rdx); SET_REG(rsi); SET_REG(rdi); SET_REG(rip); SET_REG(rsp);
    else return VD_ERR_NOTFOUND;
#undef SET_REG

    if (ptrace(PTRACE_SETREGS, (pid_t)dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 内存                                                                */
/* ------------------------------------------------------------------ */

vd_status_t vd_read_mem(const vd_debugger_t *dbg, unsigned long long addr,
                        void *buf, size_t len)
{
    if (!dbg || !buf || dbg->pid <= 0) return VD_ERR_INVAL;
    unsigned char *p = buf;
    size_t done = 0;
    while (done < len) {
        unsigned long long word;
        if (vd_platform_read_word(dbg, addr + done, &word) != 0) return VD_ERR_SYSCALL;
        size_t n = len - done < sizeof(word) ? len - done : sizeof(word);
        memcpy(p + done, &word, n);
        done += n;
    }
    return VD_OK;
}

vd_status_t vd_write_mem(vd_debugger_t *dbg, unsigned long long addr,
                         const void *buf, size_t len)
{
    if (!dbg || !buf || dbg->pid <= 0) return VD_ERR_INVAL;
    const unsigned char *p = buf;
    size_t done = 0;
    while (done < len) {
        unsigned long long old;
        if (vd_platform_read_word(dbg, addr + done, &old) != 0) return VD_ERR_SYSCALL;
        size_t n = len - done < sizeof(old) ? len - done : sizeof(old);
        unsigned long long new_word = old;
        memcpy(&new_word, p + done, n);
        if (vd_platform_write_word(dbg, addr + done, new_word) != 0) return VD_ERR_SYSCALL;
        done += n;
    }
    return VD_OK;
}
