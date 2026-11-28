/*
 * debugger.c - ptrace 核心引擎
 *
 * 实现进程启动、附加、等待、继续、单步，以及寄存器/内存访问。
 * 所有函数直接基于 Linux ptrace，不依赖 gdb。
 */
#include "internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* 断点字节操作辅助（必须保留同一 word 内的其他字节）                  */
/* ------------------------------------------------------------------ */

/* 恢复断点处的原始字节：读取当前 word（低字节是 INT3），替换回 orig_byte */
static void restore_bp_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp)
{
    errno = 0;
    long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
    if (word == -1 && errno) return;
    word = (word & ~0xffL) | (bp->orig_byte & 0xffL);
    ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr, (void *)word);
}

/* 在断点处写入 INT3 */
static void insert_bp_byte(vd_debugger_t *dbg, vd_breakpoint_t *bp)
{
    errno = 0;
    long word = ptrace(PTRACE_PEEKTEXT, dbg->pid, (void *)bp->addr, NULL);
    if (word == -1 && errno) return;
    ptrace(PTRACE_POKETEXT, dbg->pid, (void *)bp->addr,
           (void *)((word & ~0xffL) | 0xccL));
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

vd_debugger_t *vd_create(void)
{
    vd_debugger_t *dbg = vd_xmalloc(sizeof(*dbg));
    memset(dbg, 0, sizeof(*dbg));
    dbg->pid = -1;
    vd_bp_init(dbg);
    return dbg;
}

void vd_destroy(vd_debugger_t *dbg)
{
    if (!dbg) return;
    if (dbg->running && dbg->pid > 0) vd_kill(dbg);

    for (int i = 0; i < dbg->argc; ++i) free(dbg->args[i]);
    free(dbg->args);

    vd_bp_free(dbg);
    vd_elf_free(dbg);
    vd_dwarf_free(dbg);
    free(dbg->path);
    free(dbg);
}

vd_status_t vd_load(vd_debugger_t *dbg, const char *path)
{
    if (!dbg || !path) return VD_ERR_INVAL;

    free(dbg->path);
    dbg->path = vd_path_absolute(path);

    /* 检查文件是否可读 */
    if (access(dbg->path, R_OK) != 0) {
        fprintf(stderr, "veridoc: 无法读取可执行文件: %s (%s)\n",
                path, strerror(errno));
        return VD_ERR_SYSCALL;
    }

    vd_elf_free(dbg);
    vd_dwarf_free(dbg);
    dbg->initialized = 0;

    /* ELF 符号解析失败不致命，但 DWARF 信息缺失会影响源码级调试 */
    if (vd_elf_load(dbg) != 0) {
        fprintf(stderr, "veridoc: 警告: 无法解析 ELF 符号\n");
    }
    if (vd_dwarf_load(dbg) != 0) {
        fprintf(stderr, "veridoc: 警告: 未找到 DWARF 调试信息，源码级功能受限\n");
    }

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

    /* argv[0] 用程序路径 */
    dbg->argc = 1;
    while (argv[dbg->argc]) ++dbg->argc;
    dbg->args = vd_xmalloc(sizeof(char *) * (dbg->argc + 1));
    dbg->args[0] = vd_xstrdup(dbg->path ? dbg->path : argv[0]);
    for (int i = 1; i < dbg->argc; ++i)
        dbg->args[i] = vd_xstrdup(argv[i]);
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
        /* 子进程：设置被跟踪标记后执行目标程序 */
        ptrace(PTRACE_TRACEME, 0, NULL, NULL);
        raise(SIGSTOP);  /* 让自己先停下，等父进程设置好 */
        char *const default_argv[] = { dbg->path, NULL };
        char *const *av = dbg->args ? dbg->args : default_argv;
        execv(dbg->path, av);
        perror("veridoc: execv 失败");
        _exit(127);
    }

    dbg->pid = pid;
    dbg->running = 1;

    /* 等待子进程的初始 SIGSTOP */
    int status;
    if (waitpid(pid, &status, 0) < 0) {
        dbg->running = 0;
        return VD_ERR_SYSCALL;
    }
    if (!WIFSTOPPED(status)) {
        dbg->running = 0;
        return VD_ERR_STATE;
    }

    /* 继续执行，在程序入口处会因为 exec 产生 SIGTRAP 停下 */
    if (ptrace(PTRACE_CONT, pid, NULL, NULL) < 0) return VD_ERR_SYSCALL;
    int sig = vd_wait(dbg);
    if (sig < 0) return VD_ERR_SYSCALL;

    /* 进程已 exec，计算 PIE 加载基址并激活断点 */
    dbg->load_base = vd_get_load_base(pid, dbg->path);
    vd_bp_activate_all(dbg);

    return VD_OK;
}

vd_status_t vd_attach(vd_debugger_t *dbg, pid_t pid)
{
    if (!dbg || pid <= 0) return VD_ERR_INVAL;
    if (ptrace(PTRACE_ATTACH, pid, NULL, NULL) < 0) return VD_ERR_SYSCALL;
    dbg->pid = pid;
    dbg->running = 1;
    vd_wait(dbg);
    return VD_OK;
}

int vd_wait(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return VD_ERR_STATE;

    int status;
    pid_t ret;
    do {
        ret = waitpid(dbg->pid, &status, 0);
    } while (ret < 0 && errno == EINTR);

    if (ret < 0) {
        dbg->running = 0;
        return VD_ERR_SYSCALL;
    }

    if (WIFEXITED(status) || WIFSIGNALED(status)) {
        dbg->running = 0;
        dbg->stop_signal = 0;
        return 0;  /* 进程结束 */
    }

    if (WIFSTOPPED(status)) {
        dbg->stop_signal = WSTOPSIG(status);

        /* 获取停止时的指令地址 */
        vd_regs_t regs;
        if (vd_get_regs(dbg, &regs) == VD_OK)
            dbg->stop_addr = regs.rip;

        /* 处理断点命中：rip 指向 INT3 之后，需要回退一条指令 */
        vd_breakpoint_t *bp = vd_bp_find_by_addr(dbg, dbg->stop_addr - 1);
        if (bp && dbg->stop_signal == SIGTRAP) {
            bp->hit_count++;
            /* 恢复原始字节（保留 word 其余字节），并把 rip 回退到断点地址 */
            restore_bp_byte(dbg, bp);
            bp->activated = 0;  /* 断点当前处于“已恢复”状态 */
            regs.rip = bp->addr;
            ptrace(PTRACE_SETREGS, dbg->pid, NULL, &regs);
            dbg->stop_addr = bp->addr;
        }

        return dbg->stop_signal;
    }

    return VD_ERR_STATE;
}

/* 内部：单步执行一条指令，忽略断点 */
static vd_status_t vd_step_internal(vd_debugger_t *dbg)
{
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    /* 先恢复有可能是断点的字节，再单步 */
    vd_breakpoint_t *bp = vd_bp_find_by_addr(dbg, regs.rip);
    if (bp) restore_bp_byte(dbg, bp);

    if (ptrace(PTRACE_SINGLESTEP, dbg->pid, NULL, NULL) < 0)
        return VD_ERR_SYSCALL;
    vd_wait(dbg);

    /* 单步完成后重新插入断点 */
    if (bp) insert_bp_byte(dbg, bp);
    return VD_OK;
}

vd_status_t vd_step(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    return vd_step_internal(dbg);
}

vd_status_t vd_next(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) != VD_OK) return VD_ERR_SYSCALL;

    /* 读取当前指令，判断是否是 call 指令（E8 / FF / 9A） */
    unsigned long word = 0;
    if (vd_read_mem(dbg, regs.rip, &word, sizeof(word)) != VD_OK)
        return vd_step_internal(dbg);

    unsigned char op = word & 0xff;
    int is_call = (op == 0xe8 || op == 0x9a || op == 0xff);

    if (is_call) {
        /* 跨过 call：单步到 call 的下一条指令 */
        unsigned long next = regs.rip + (op == 0xe8 ? 5 : 2);
        vd_breakpoint_t *saved = NULL;
        /* 在下一条指令临时插断点 */
        unsigned long word2 = 0;
        if (vd_read_mem(dbg, next, &word2, sizeof(word2)) == VD_OK) {
            ptrace(PTRACE_POKETEXT, dbg->pid, (void *)next,
                   (void *)((word2 & ~0xffL) | 0xccL));
            saved = vd_bp_find_by_addr(dbg, next);
        }
        if (ptrace(PTRACE_CONT, dbg->pid, NULL, NULL) < 0)
            return VD_ERR_SYSCALL;
        vd_wait(dbg);
        if (saved) {
            /* 恢复原断点逻辑由 vd_wait 处理 */
        } else {
            /* 恢复临时断点字节 */
            ptrace(PTRACE_POKETEXT, dbg->pid, (void *)next, (void *)word2);
            vd_regs_t r;
            if (vd_get_regs(dbg, &r) == VD_OK) {
                r.rip = next;
                ptrace(PTRACE_SETREGS, dbg->pid, NULL, &r);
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
    vd_frame_t *frames = vd_backtrace(dbg, 2, NULL);
    if (!frames) return VD_ERR_STATE;

    /* 在当前函数的返回地址处设临时断点 */
    unsigned long ret_addr = frames[0].addr;
    vd_free(frames);

    unsigned long word = 0;
    if (vd_read_mem(dbg, ret_addr, &word, sizeof(word)) != VD_OK)
        return VD_ERR_SYSCALL;
    ptrace(PTRACE_POKETEXT, dbg->pid, (void *)ret_addr,
           (void *)((word & ~0xffL) | 0xccL));

    if (ptrace(PTRACE_CONT, dbg->pid, NULL, NULL) < 0)
        return VD_ERR_SYSCALL;
    vd_wait(dbg);

    /* 恢复返回地址处的字节 */
    ptrace(PTRACE_POKETEXT, dbg->pid, (void *)ret_addr, (void *)word);
    vd_regs_t r;
    if (vd_get_regs(dbg, &r) == VD_OK) {
        r.rip = ret_addr;
        ptrace(PTRACE_SETREGS, dbg->pid, NULL, &r);
        dbg->stop_addr = ret_addr;
    }
    return VD_OK;
}

vd_status_t vd_continue(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    /* 若当前正停在断点处（vd_wait 命中后已恢复字节并回退 rip），
     * 需要先单步越过这条指令，再重新插入断点，否则会立刻重复命中。 */
    vd_regs_t regs;
    if (vd_get_regs(dbg, &regs) == VD_OK) {
        vd_breakpoint_t *bp = vd_bp_find_by_addr(dbg, regs.rip);
        if (bp) {
            restore_bp_byte(dbg, bp);  /* 确保原字节在位 */
            if (ptrace(PTRACE_SINGLESTEP, dbg->pid, NULL, NULL) < 0)
                return VD_ERR_SYSCALL;
            vd_wait(dbg);
            insert_bp_byte(dbg, bp);   /* 重新插入 INT3 */
            bp->activated = 1;
        }
    }

    if (ptrace(PTRACE_CONT, dbg->pid, NULL, NULL) < 0)
        return VD_ERR_SYSCALL;
    vd_wait(dbg);
    return VD_OK;
}

vd_status_t vd_kill(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return VD_ERR_INVAL;
    kill(dbg->pid, SIGKILL);
    if (dbg->running) waitpid(dbg->pid, NULL, 0);
    dbg->running = 0;
    dbg->pid = -1;
    return VD_OK;
}

int vd_is_running(const vd_debugger_t *dbg)
{
    return dbg ? dbg->running : 0;
}

pid_t vd_pid(const vd_debugger_t *dbg)
{
    return dbg ? dbg->pid : -1;
}

/* ------------------------------------------------------------------ */
/* 寄存器                                                              */
/* ------------------------------------------------------------------ */

vd_status_t vd_get_regs(const vd_debugger_t *dbg, vd_regs_t *regs)
{
    if (!dbg || !regs || dbg->pid <= 0) return VD_ERR_INVAL;
    struct user_regs_struct r;
    if (ptrace(PTRACE_GETREGS, dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;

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

vd_status_t vd_set_reg(vd_debugger_t *dbg, const char *name, unsigned long long value)
{
    if (!dbg || !name || dbg->pid <= 0) return VD_ERR_INVAL;
    struct user_regs_struct r;
    if (ptrace(PTRACE_GETREGS, dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;

#define SET_REG(n) else if (strcmp(name, #n) == 0) r.n = value
    if (0) ;
    SET_REG(r15); SET_REG(r14); SET_REG(r13); SET_REG(r12);
    SET_REG(rbp); SET_REG(rbx); SET_REG(r11); SET_REG(r10);
    SET_REG(r9);  SET_REG(r8);  SET_REG(rax); SET_REG(rcx);
    SET_REG(rdx); SET_REG(rsi); SET_REG(rdi); SET_REG(rip);
    SET_REG(rsp);
    else return VD_ERR_NOTFOUND;
#undef SET_REG

    if (ptrace(PTRACE_SETREGS, dbg->pid, NULL, &r) < 0) return VD_ERR_SYSCALL;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 内存                                                                */
/* ------------------------------------------------------------------ */

vd_status_t vd_read_mem(const vd_debugger_t *dbg, unsigned long addr,
                        void *buf, size_t len)
{
    if (!dbg || !buf || dbg->pid <= 0) return VD_ERR_INVAL;
    unsigned char *p = buf;
    size_t done = 0;

    while (done < len) {
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid,
                           (void *)(addr + done), NULL);
        if (word == -1 && errno) return VD_ERR_SYSCALL;
        size_t n = len - done < sizeof(word) ? len - done : sizeof(word);
        memcpy(p + done, &word, n);
        done += n;
    }
    return VD_OK;
}

vd_status_t vd_write_mem(vd_debugger_t *dbg, unsigned long addr,
                         const void *buf, size_t len)
{
    if (!dbg || !buf || dbg->pid <= 0) return VD_ERR_INVAL;
    const unsigned char *p = buf;
    size_t done = 0;

    while (done < len) {
        errno = 0;
        long word = ptrace(PTRACE_PEEKTEXT, dbg->pid,
                           (void *)(addr + done), NULL);
        if (word == -1 && errno) return VD_ERR_SYSCALL;
        size_t n = len - done < sizeof(word) ? len - done : sizeof(word);
        unsigned long new_word = word;
        memcpy(&new_word, p + done, n);
        if (ptrace(PTRACE_POKETEXT, dbg->pid, (void *)(addr + done),
                   (void *)new_word) < 0)
            return VD_ERR_SYSCALL;
        done += n;
    }
    return VD_OK;
}
