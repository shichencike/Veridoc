/*
 * backend.c - Windows 调试后端
 *
 * 完全基于 Win32 Debug API，不使用 gdb：
 *   - CreateProcess(DEBUG_PROCESS) 启动被调试进程
 *   - WaitForDebugEvent / ContinueDebugEvent 接收调试事件
 *   - GetThreadContext / SetThreadContext 读写寄存器
 *   - ReadProcessMemory / WriteProcessMemory 读写内存
 *   - 软件断点用 INT3 (0xCC)，异常 EXCEPTION_BREAKPOINT
 */
#include "internal.h"

#include <stdio.h>
#include <tlhelp32.h>

/* ------------------------------------------------------------------ */
/* 平台内存读写                                                        */
/* ------------------------------------------------------------------ */

int vd_platform_read_word(const vd_debugger_t *dbg, unsigned long long addr,
                          unsigned long long *word)
{
    if (!dbg || !word || !dbg->h_process) return -1;
    SIZE_T read = 0;
    unsigned char buf[sizeof(unsigned long long)];
    if (!ReadProcessMemory(dbg->h_process,
                           (LPCVOID)(ULONG_PTR)addr, buf, sizeof(buf), &read))
        return -1;
    memcpy(word, buf, sizeof(buf));
    return 0;
}

int vd_platform_write_word(const vd_debugger_t *dbg, unsigned long long addr,
                           unsigned long long word)
{
    if (!dbg || !dbg->h_process) return -1;
    SIZE_T written = 0;
    unsigned char buf[sizeof(word)];
    memcpy(buf, &word, sizeof(buf));
    if (!WriteProcessMemory(dbg->h_process,
                            (LPVOID)(ULONG_PTR)addr, buf, sizeof(buf), &written))
        return -1;
    return 0;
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
    dbg->h_process = INVALID_HANDLE_VALUE;
    dbg->h_thread = INVALID_HANDLE_VALUE;
    dbg->debug_event = vd_xmalloc(sizeof(DEBUG_EVENT));
    memset(dbg->debug_event, 0, sizeof(DEBUG_EVENT));
    vd_thread_common_init(dbg);
    vd_bp_common_init(dbg);
    vd_watch_common_init(dbg);
    vd_catch_common_init(dbg);
    return dbg;
}

void vd_destroy(vd_debugger_t *dbg)
{
    if (!dbg) return;
    if (dbg->running) {
        /* attach 来的进程只是"借用"：调试器退出时放手，不杀它。 */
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
    free(dbg->debug_event);
    free(dbg);
}

vd_status_t vd_load(vd_debugger_t *dbg, const char *path)
{
    if (!dbg || !path) return VD_ERR_INVAL;
    free(dbg->path);
    dbg->path = vd_path_absolute(path);

    vd_sym_free(dbg);
    vd_lines_free(dbg);
    vd_vars_free(dbg);
    dbg->initialized = 0;

    if (vd_sym_load(dbg) != 0)
        fprintf(stderr, "veridoc: 警告: 无法解析 PE 符号表\n");
    if (vd_lines_load(dbg) != 0)
        fprintf(stderr, "veridoc: 提示: 未找到 DWARF 行号信息（MSVC PDB 暂不支持）\n");
    if (vd_vars_load(dbg) != 0)
        fprintf(stderr, "veridoc: 提示: 未找到 DWARF 变量信息，print 局部变量受限\n");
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

/* 构造命令行字符串 */
static char *build_cmdline(vd_debugger_t *dbg)
{
    size_t cap = 4096, len = 0;
    char *cmd = vd_xmalloc(cap);
    cmd[0] = '"'; len = 1;
    strcpy(cmd + len, dbg->path); len += strlen(dbg->path);
    cmd[len++] = '"';
    for (int i = 1; i < dbg->argc; ++i) {
        if (len + strlen(dbg->args[i]) + 4 > cap) break;
        cmd[len++] = ' ';
        if (strchr(dbg->args[i], ' ')) {
            cmd[len++] = '"';
            strcpy(cmd + len, dbg->args[i]); len += strlen(dbg->args[i]);
            cmd[len++] = '"';
        } else {
            strcpy(cmd + len, dbg->args[i]); len += strlen(dbg->args[i]);
        }
    }
    cmd[len] = '\0';
    return cmd;
}

vd_status_t vd_run(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->initialized || !dbg->path) return VD_ERR_STATE;

    char *cmdline = build_cmdline(dbg);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);

    BOOL ok = CreateProcessA(
        NULL, cmdline, NULL, NULL, FALSE,
        DEBUG_PROCESS | DEBUG_ONLY_THIS_PROCESS,
        NULL, NULL, &si, &pi);
    free(cmdline);

    if (!ok) { fprintf(stderr, "veridoc: CreateProcess 失败 (%lu)\n", GetLastError()); return VD_ERR_SYSCALL; }

    dbg->h_process = pi.hProcess;
    dbg->h_thread = pi.hThread;
    dbg->process_id = pi.dwProcessId;
    dbg->thread_id = pi.dwThreadId;
    dbg->pid = pi.dwProcessId;
    dbg->main_pid = pi.dwProcessId;
    dbg->running = 1;
    vd_frame_reset(dbg);

    vd_thread_common_init(dbg);
    int ti = vd_thread_add(dbg, (long long)pi.dwThreadId);
    if (ti >= 0) { dbg->threads[ti].started = 1; dbg->threads[ti].stopped = 1; }
    dbg->cur_thread = (ti >= 0) ? ti : -1;

    /* 等待初始断点（系统在每个进程启动时会下 INT3） */
    vd_wait(dbg);

    /* 获取映像基址并激活断点 */
    dbg->load_base = 0;
    DEBUG_EVENT *ev = (DEBUG_EVENT *)dbg->debug_event;
    if (ev->dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT) {
        dbg->load_base = (unsigned long long)(ULONG_PTR)
                         ev->u.CreateProcessInfo.lpBaseOfImage;
    }
    vd_bp_activate_all(dbg);
    return VD_OK;
}

/* 取进程主映像路径，供 attach 前装载符号。
   PROCESS_QUERY_LIMITED_INFORMATION 比 PROCESS_QUERY_INFORMATION 权限要求
   更低，普通用户对自己的进程即可成功。 */
vd_status_t vd_process_image(pid_t pid, char *out, size_t out_len)
{
    if (!out || out_len < 2) return VD_ERR_INVAL;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return VD_ERR_NOTFOUND;
    DWORD n = (DWORD)out_len;
    BOOL ok = QueryFullProcessImageNameA(h, 0, out, &n);
    CloseHandle(h);
    if (!ok) { out[0] = '\0'; return VD_ERR_NOTFOUND; }
    return VD_OK;
}

/*
 * 启用 SeDebugPrivilege。
 *
 * 这不是"任意权限"——它给的是"绕过 ACL 打开任意进程/线程句柄"的能力：
 * 有了它才能对其它会话、提升过的进程做 OpenProcess(PROCESS_ALL_ACCESS)、
 * ReadProcessMemory / WriteProcessMemory。没有它，attach 普通程序之外
 * 的目标基本都会 ACCESS_DENIED。
 *
 * 两个必须知道的限制：
 *   - 管理员令牌里这项默认是 disabled 的，必须显式 AdjustTokenPrivileges；
 *   - 受保护进程（PPL：lsass、反作弊、部分服务）即使启用也打不开。
 */
static void enable_debug_privilege(void)
{
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return;

    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueA(NULL, SE_DEBUG_NAME, &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), NULL, NULL);
    /* AdjustTokenPrivileges 只要参数合法就返回 TRUE，
       真正的结果要看 GetLastError == ERROR_NOT_ALL_ASSIGNED。 */

    CloseHandle(token);
}

vd_status_t vd_attach(vd_debugger_t *dbg, pid_t pid)
{
    if (!dbg || pid <= 0) return VD_ERR_INVAL;

    enable_debug_privilege();

    if (!DebugActiveProcess((DWORD)pid)) return VD_ERR_SYSCALL;

    /* attach 与 launch 的根本区别：调试器退出时不能连带杀死目标。
       少了这一句，用户一 quit，正在跑的程序就没了。 */
    DebugSetProcessKillOnExit(FALSE);

    dbg->process_id = (DWORD)pid;
    dbg->pid = pid;
    dbg->main_pid = pid;
    dbg->attached = 1;
    vd_thread_common_init(dbg);
    dbg->h_process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, (DWORD)pid);
    if (!dbg->h_process) {
        /* 权限不足时退一步：只读 + 可写内存 + 可挂起，够看和改变量 */
        dbg->h_process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
                                     PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                                     PROCESS_SUSPEND_RESUME, FALSE, (DWORD)pid);
    }
    dbg->running = 1;
    vd_wait(dbg);
    /* 附加后获取映像基址 */
    MEMORY_BASIC_INFORMATION mbi;
    if (dbg->h_process && VirtualQueryEx(dbg->h_process, NULL, &mbi, sizeof(mbi)))
        dbg->load_base = (unsigned long long)(ULONG_PTR)mbi.AllocationBase;
    vd_bp_activate_all(dbg);
    return VD_OK;
}

vd_status_t vd_detach(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    /* 顺序不能反：先把所有 INT3 换成原字节，再放手。否则目标恢复执行时
       踩到自己"从没设过"的断点，直接以 EXCEPTION_BREAKPOINT 崩掉。 */
    vd_bp_disable_all(dbg);

    if (dbg->main_pid > 0)
        DebugActiveProcessStop((DWORD)dbg->main_pid);

    if (dbg->h_thread) { CloseHandle(dbg->h_thread); dbg->h_thread = NULL; }
    if (dbg->h_process) { CloseHandle(dbg->h_process); dbg->h_process = NULL; }

    dbg->running = 0;
    dbg->attached = 0;
    vd_thread_common_free(dbg);
    return VD_OK;
}

/* 在目标进程里调用一个函数。
 *
 * 手法和 POSIX 侧、以及 inject 完全一致：在目标里申请一块可执行内存，
 * 写一段调用桩，把 rip/rsp 临时指过去跑一趟，桩尾 int3 停回调试器，
 * 读回 rax 再还原现场。不用 CreateRemoteThread——那样会和调试事件流打架，
 * 还会让目标短暂脱离调试器控制。
 *
 * Win64 调用约定与 SysV 的差别，桩生成时必须逐条对上：
 *   - 前 4 个整型参数走 rcx / rdx / r8 / r9（SysV 是 rdi/rsi/rdx/rcx）；
 *   - 调用方必须在栈上预留 32 字节"影子空间"（home space），
 *     被调函数可以直接把参数存进去，不预留就会被写坏；
 *   - 进函数时 rsp % 16 == 8（call 压了 8 字节返回地址），
 *     所以 sub rsp 的值要选成让 call 之后满足这个对齐。
 *
 * 见桩里注释的 [A]/[B] 两段：A 准备参数并 call，B 回来写结果再 int3。 */
vd_status_t vd_call(vd_debugger_t *dbg, unsigned long long addr,
                    unsigned long long *ret, int nargs,
                    unsigned long long a1, unsigned long long a2,
                    unsigned long long a3, unsigned long long a4)
{
    if (!dbg || !dbg->running || addr == 0) return VD_ERR_INVAL;
    if (nargs > 4) return VD_ERR_NOTSUP;

    vd_regs_t saved;
    if (vd_get_regs(dbg, &saved) != VD_OK) return VD_ERR_SYSCALL;

    /* 一块 4KB 的可执行内存：桩在最前面，结果槽放在 +0x800 */
    const size_t area_bytes = 0x1000;
    unsigned long long area = vd_inject_alloc(dbg, area_bytes);
    if (!area) return VD_ERR_NOMEM;

    vd_status_t retcode = VD_ERR_SYSCALL;
    unsigned char *buf = (unsigned char *)calloc(1, 256);
    if (!buf) { vd_inject_free(dbg, area, area_bytes); return VD_ERR_NOMEM; }
    memset(buf, 0x90, 256);                 /* nop 填充，反汇编时更好读 */

    unsigned char *w = buf;
    w = vd_emit_mov_imm64(w, 1, a1);        /* mov rcx, a1 */
    w = vd_emit_mov_imm64(w, 2, a2);        /* mov rdx, a2 */
    w = vd_emit_mov_imm64(w, 8, a3);        /* mov r8,  a3 */
    w = vd_emit_mov_imm64(w, 9, a4);        /* mov r9,  a4 */

    w = vd_emit_mov_imm64(w, 0, addr);      /* mov rax, 目标函数 */
    /* sub rsp, 0x28：32 字节影子空间 + 8 字节对齐补偿。
       调用前 rsp 对齐到 16，sub 之后是 16n-0x28，call 再压 8 字节，
       进函数时正好是 (16n-0x30) ≡ 8 (mod 16)，符合 Win64 要求。 */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xEC; *w++ = 0x28;   /* sub rsp, 0x28 */
    *w++ = 0xFF; *w++ = 0xD0;                             /* call rax      */
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xC4; *w++ = 0x28;   /* add rsp, 0x28 */

    w = vd_emit_mov_imm64(w, 2, area + 0x800);            /* mov rdx, 结果槽 */
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x02;                /* mov [rdx], rax  */
    *w++ = 0xCC;                                          /* int3            */

    if (vd_write_mem(dbg, area, buf, 256) != VD_OK) {
        free(buf);
        vd_inject_free(dbg, area, area_bytes);
        return VD_ERR_SYSCALL;
    }
    free(buf);

    vd_regs_t regs = saved;
    regs.rip = area;
    /* 栈顶放在桩区之后的 0x700 处并向下对齐到 16：
       栈用到的空间（几十字节）和桩、结果槽互不重叠。 */
    regs.rsp = (area + 0x700) & ~0xFULL;
    regs.rbp = 0;

    if (vd_set_regs(dbg, &regs) != VD_OK) {
        vd_inject_free(dbg, area, area_bytes);
        return VD_ERR_SYSCALL;
    }

    unsigned long long rax = 0;
    vd_status_t rc = vd_inject_continue(dbg, &rax);

    unsigned long long result = 0;
    vd_read_mem(dbg, area + 0x800, &result, sizeof(result));

    /* 信号必须在复原之前读走：下面几行会把 stop_signal 清掉。
       只有撞到 int3（EXCEPTION_BREAKPOINT 映射成的 5 = SIGTRAP）
       才说明桩跑完了；任何其它信号（比如访问违例 11）都算调用失败，
       哪怕结果槽里“看起来”有个值也不能信。 */
    int stop_sig = (int)dbg->stop_signal;

    vd_set_regs(dbg, &saved);
    dbg->stop_signal = 0;
    dbg->stop_addr = saved.rip;
    vd_inject_free(dbg, area, area_bytes);

    if (rc == VD_OK && stop_sig == 5 /* SIGTRAP */) retcode = VD_OK;
    if (retcode != VD_OK) return retcode;
    if (ret) *ret = result;
    return VD_OK;
}

/* 设置/清除单步标志 */
static void set_single_step(vd_debugger_t *dbg, int on)
{
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return;
    if (on) ctx.EFlags |= 0x100;
    else ctx.EFlags &= ~0x100u;
    SetThreadContext(dbg->h_thread, &ctx);
}

/* ------------------------------------------------------------------ */
/* 硬件监视点：x86 调试寄存器 DR0-DR3 / DR6 / DR7                       */
/* ------------------------------------------------------------------ */

/* R/W: 01 = 写断点, 11 = 读写（x86 无纯读断点）
 * LEN: 00=1B, 01=2B, 11=4B, 10=8B */
static void win_dr7_config(DWORD64 *dr7, int dr, unsigned long size, int type)
{
    int rw = (type == 0) ? 1 : 3;
    int len = (size == 2) ? 1 : (size == 8) ? 2 : (size == 4) ? 3 : 0;
    *dr7 &= ~((DWORD64)3 << (16 + 2 * dr));
    *dr7 &= ~((DWORD64)3 << (18 + 2 * dr));
    *dr7 |= ((DWORD64)rw << (16 + 2 * dr)) | ((DWORD64)len << (18 + 2 * dr));
    *dr7 &= ~((DWORD64)1 << (2 * dr));
    *dr7 &= ~((DWORD64)1 << (2 * dr + 1));
    *dr7 |= (DWORD64)1 << (2 * dr);
}

int vd_platform_set_debug_reg(const vd_debugger_t *dbg, int dr,
                              unsigned long long addr, unsigned long size, int type)
{
    if (!dbg || dr < 0 || dr > 3 || !dbg->h_thread) return -1;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return -1;

    switch (dr) {
    case 0: ctx.Dr0 = addr; break;
    case 1: ctx.Dr1 = addr; break;
    case 2: ctx.Dr2 = addr; break;
    default: ctx.Dr3 = addr; break;
    }
    ctx.Dr6 &= ~((DWORD64)0xf);
    win_dr7_config(&ctx.Dr7, dr, size, type);
    return SetThreadContext(dbg->h_thread, &ctx) ? 0 : -1;
}

int vd_platform_clear_debug_reg(const vd_debugger_t *dbg, int dr)
{
    if (!dbg || dr < 0 || dr > 3 || !dbg->h_thread) return -1;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return -1;

    ctx.Dr7 &= ~((DWORD64)3 << (16 + 2 * dr));
    ctx.Dr7 &= ~((DWORD64)3 << (18 + 2 * dr));
    ctx.Dr7 &= ~((DWORD64)1 << (2 * dr));
    ctx.Dr7 &= ~((DWORD64)1 << (2 * dr + 1));
    switch (dr) {
    case 0: ctx.Dr0 = 0; break;
    case 1: ctx.Dr1 = 0; break;
    case 2: ctx.Dr2 = 0; break;
    default: ctx.Dr3 = 0; break;
    }
    return SetThreadContext(dbg->h_thread, &ctx) ? 0 : -1;
}

int vd_platform_debug_hit_mask(const vd_debugger_t *dbg)
{
    if (!dbg || !dbg->h_thread) return 0;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return 0;
    int mask = (int)(ctx.Dr6 & 0xf);
    if (mask) {
        ctx.Dr6 &= ~((DWORD64)0xf);
        SetThreadContext(dbg->h_thread, &ctx);
    }
    return mask;
}

static unsigned long long get_reg_hex(const CONTEXT *ctx, const char *name)
{
#define R(n) if (strcmp(name, #n) == 0) return ctx->n
    R(Rax); R(Rbx); R(Rcx); R(Rdx); R(Rsi); R(Rdi); R(Rbp); R(Rsp);
    R(R8); R(R9); R(R10); R(R11); R(R12); R(R13); R(R14); R(R15); R(Rip);
#undef R
    return 0;
}

/* 把 Win32 异常码映射为统一的信号编号，便于与 POSIX 侧 catch 语义一致。
   返回 0 表示该异常不映射为可捕获信号。 */
static int vd_win_exception_signal(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:          return 11; /* SIGSEGV */
    case EXCEPTION_INT_DIVIDE_BY_ZERO:        return 8;  /* SIGFPE  */
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:        return 8;
    case EXCEPTION_INT_OVERFLOW:              return 8;
    case EXCEPTION_ILLEGAL_INSTRUCTION:       return 4;  /* SIGILL  */
    case EXCEPTION_PRIV_INSTRUCTION:          return 4;
    case EXCEPTION_BREAKPOINT:                return 5;  /* SIGTRAP */
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:     return 11;
    case EXCEPTION_STACK_OVERFLOW:            return 11;
    default:                                  return 0;
    }
}

/* 消费条件断点跳过时产生的单步异常；0 = 成功，非 0 = 进程已退出/出错 */
static int vd_win_consume_single_step(vd_debugger_t *dbg)
{
    DEBUG_EVENT *ev = (DEBUG_EVENT *)dbg->debug_event;
    for (;;) {
        memset(ev, 0, sizeof(DEBUG_EVENT));
        if (!WaitForDebugEvent(ev, INFINITE)) return -1;

        if (ev->dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
            DWORD code = ev->u.Exception.ExceptionRecord.ExceptionCode;
            if (code == EXCEPTION_SINGLE_STEP) {
                set_single_step(dbg, 0);
                ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
                return 0;
            }
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_EXCEPTION_NOT_HANDLED);
            continue;
        }
        if (ev->dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) {
            dbg->running = 0;
            dbg->stop_signal = 0;
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            return -1;
        }
        ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
    }
}

/* 等待一个调试事件并处理断点命中；返回停止原因码 */
int vd_wait(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    dbg->catch_hit_signal = 0;
    DEBUG_EVENT *ev = (DEBUG_EVENT *)dbg->debug_event;
    for (;;) {
        memset(ev, 0, sizeof(DEBUG_EVENT));
        if (!WaitForDebugEvent((DEBUG_EVENT *)ev, INFINITE)) {
            dbg->running = 0;
            return VD_ERR_SYSCALL;
        }

        switch (ev->dwDebugEventCode) {
        case EXCEPTION_DEBUG_EVENT: {
            /* 记录事件所属线程，并把它登记为停止状态（Windows 端 all-stop 的最小实现：
               调试事件期间只有报告事件的线程被系统挂起，这里如实标注） */
            dbg->thread_id = ev->dwThreadId;
            {
                int ti2 = vd_thread_find(dbg, (long long)ev->dwThreadId);
                if (ti2 < 0) ti2 = vd_thread_add(dbg, (long long)ev->dwThreadId);
                if (ti2 >= 0) {
                    dbg->cur_thread = ti2;
                    dbg->threads[ti2].stopped = 1;
                    dbg->threads[ti2].started = 1;
                }
            }
            DWORD code = ev->u.Exception.ExceptionRecord.ExceptionCode;
            if (code == EXCEPTION_BREAKPOINT) {
                /* 获取发生异常的线程上下文 */
                HANDLE hThread = OpenThread(THREAD_ALL_ACCESS, FALSE, ev->dwThreadId);
                if (hThread) {
                    CONTEXT ctx;
                    memset(&ctx, 0, sizeof(ctx));
                    ctx.ContextFlags = CONTEXT_FULL;
                    GetThreadContext(hThread, &ctx);
                    unsigned long long bp_addr = (unsigned long long)ctx.Rip - 1;
                    vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, bp_addr);
                    if (bp) {
                        bp->hit_count++;
                        /* 恢复原字节，回退 RIP */
                        vd_bp_restore_byte(dbg, bp);
                        ctx.Rip = bp_addr;
                        SetThreadContext(hThread, &ctx);
                        dbg->h_thread = hThread;
                        dbg->stop_addr = bp_addr;
                        dbg->stop_signal = 5; /* SIGTRAP 等价 */

                        int skip = 0;
                        /* ignore：接下来 N 次命中直接跳过，不报告也不求条件 */
                        if (bp->ignore_count > 0) {
                            bp->ignore_count--;
                            skip = 1;
                        }
                        if (!skip && bp->condition && *bp->condition) {
                            vd_frame_reset(dbg);
                            int truth = 0;
                            if (vd_eval_condition(dbg, bp->condition, &truth) == 0 &&
                                !truth)
                                skip = 1;
                            vd_frame_reset(dbg);
                        }
                        if (!skip && dbg->until_skip_addr && bp_addr == dbg->until_skip_addr)
                            skip = 1;

                        if (skip) {
                            /* 单步越过，重插断点后继续等待 */
                            set_single_step(dbg, 1);
                            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId,
                                               DBG_CONTINUE);
                            if (vd_win_consume_single_step(dbg) != 0)
                                return dbg->stop_signal;
                            vd_bp_insert_byte(dbg, bp);
                            continue;
                        }
                        /* 一次性断点：命中后删除（字节已恢复、RIP 已回退） */
                        if (bp->temporary) {
                            int idx = (int)(bp - dbg->bps) + 1;
                            vd_bp_common_remove(dbg, idx);
                        }
                        dbg->until_skip_addr = 0;
                        ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
                        return dbg->stop_signal;
                    }
                    CloseHandle(hThread);
                }
                /* 系统初始断点：直接继续 */
                ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
                continue;
            }
            if (code == EXCEPTION_SINGLE_STEP) {
                int mask = vd_platform_debug_hit_mask(dbg);
                if (mask) {
                    /* 数据断点命中：不回退 RIP（触发指令已完成） */
                    HANDLE hThread = OpenThread(THREAD_ALL_ACCESS, FALSE, ev->dwThreadId);
                    if (hThread) {
                        CONTEXT ctx;
                        memset(&ctx, 0, sizeof(ctx));
                        ctx.ContextFlags = CONTEXT_FULL;
                        GetThreadContext(hThread, &ctx);
                        dbg->h_thread = hThread;
                        dbg->stop_addr = (unsigned long long)ctx.Rip;
                        dbg->stop_signal = 5;
                    }
                    for (int d = 0; d < 4; ++d) {
                        if (mask & (1 << d)) {
                            vd_watchpoint_t *w = vd_watch_common_find_by_dr(dbg, d);
                            if (w) ++w->hit_count;
                        }
                    }
                    vd_frame_reset(dbg);
                    ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
                    return dbg->stop_signal;
                }
                /* 普通单步：保持原有转发行为，不破坏 step/next */
                ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_EXCEPTION_NOT_HANDLED);
                continue;
            }
            /* 其他异常（访问违规等）：先查是否被 catch 捕获 */
            {
                int signo = vd_win_exception_signal(code);
                if (signo > 0 && signo != 5 && vd_catch_common_has(dbg, signo)) {
                    HANDLE hThread = OpenThread(THREAD_ALL_ACCESS, FALSE, ev->dwThreadId);
                    if (hThread) {
                        CONTEXT ctx;
                        memset(&ctx, 0, sizeof(ctx));
                        ctx.ContextFlags = CONTEXT_FULL;
                        GetThreadContext(hThread, &ctx);
                        dbg->h_thread = hThread;
                        dbg->stop_addr = (unsigned long long)ctx.Rip;
                    }
                    vd_catch_common_hit(dbg, signo);
                    dbg->catch_hit_signal = signo;
                    dbg->stop_signal = signo;
                    vd_frame_reset(dbg);
                    ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
                    return signo;
                }
            }
            /* 未捕获的异常：交给应用，若未处理则继续 */
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_EXCEPTION_NOT_HANDLED);
            continue;
        }
        case CREATE_THREAD_DEBUG_EVENT: {
            int ti = vd_thread_add(dbg, (long long)ev->dwThreadId);
            if (ti >= 0) { dbg->threads[ti].started = 1; dbg->threads[ti].stopped = 0; }
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            continue;
        }
        case LOAD_DLL_DEBUG_EVENT:
        case UNLOAD_DLL_DEBUG_EVENT:
        case OUTPUT_DEBUG_STRING_EVENT:
        case 10: /* RIP_INFO */
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            continue;
        case EXIT_THREAD_DEBUG_EVENT: {
            vd_thread_remove(dbg, (long long)ev->dwThreadId);
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            continue;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            dbg->running = 0;
            dbg->stop_signal = 0;
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            return 0;
        case CREATE_PROCESS_DEBUG_EVENT:
            dbg->h_process = ev->u.CreateProcessInfo.hProcess;
            dbg->h_thread = ev->u.CreateProcessInfo.hThread;
            dbg->load_base = (unsigned long long)(ULONG_PTR)
                         ev->u.CreateProcessInfo.lpBaseOfImage;
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            continue;
        default:
            ContinueDebugEvent(ev->dwProcessId, ev->dwThreadId, DBG_CONTINUE);
            continue;
        }
    }
}

/* 继续执行（越过当前断点） */
vd_status_t vd_continue(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);

    /* 若停在断点处：单步越过再重新插入 */
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(dbg->h_thread, &ctx)) {
        vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, (unsigned long long)ctx.Rip);
        if (bp) {
            vd_bp_restore_byte(dbg, bp);
            set_single_step(dbg, 1);
            ContinueDebugEvent(dbg->process_id, dbg->thread_id, DBG_CONTINUE);
            vd_wait(dbg);  /* 消费单步异常 */
            set_single_step(dbg, 0);
            vd_bp_insert_byte(dbg, bp);
        }
    }

    if (!ContinueDebugEvent(dbg->process_id, dbg->thread_id, DBG_CONTINUE))
        return VD_ERR_SYSCALL;
    vd_wait(dbg);
    return VD_OK;
}

/* 单步：设置 TF，继续，消费单步异常 */
static vd_status_t vd_step_internal(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    vd_frame_reset(dbg);
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;

    vd_breakpoint_t *bp = vd_bp_common_find_by_addr(dbg, (unsigned long)ctx.Rip);
    if (bp) vd_bp_restore_byte(dbg, bp);

    set_single_step(dbg, 1);
    ContinueDebugEvent(dbg->process_id, dbg->thread_id, DBG_CONTINUE);
    vd_wait(dbg);
    set_single_step(dbg, 0);
    if (bp) vd_bp_insert_byte(dbg, bp);
    return VD_OK;
}

vd_status_t vd_stepi(vd_debugger_t *dbg) { return vd_step_internal(dbg); }

vd_status_t vd_nexti(vd_debugger_t *dbg)
{
    if (!dbg || !dbg->running) return VD_ERR_STATE;

    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;

    unsigned long long word = 0;
    if (vd_platform_read_word(dbg, (unsigned long long)ctx.Rip, &word) != 0)
        return vd_step_internal(dbg);

    unsigned char op = (unsigned char)(word & 0xff);
    if (op != 0xe8 && op != 0x9a && op != 0xff)
        return vd_step_internal(dbg);   /* 非 call：退化为普通单步 */

    /* call：在下一条指令处放一次性断点，运行到调用返回 */
    unsigned long long next = (unsigned long long)ctx.Rip + (op == 0xe8 ? 5 : 2);
    char loc[64];
    snprintf(loc, sizeof(loc), "0x%llx", next);
    if (vd_break_temp(dbg, loc) != VD_OK) return vd_step_internal(dbg);
    return vd_continue(dbg);
}

vd_status_t vd_finish(vd_debugger_t *dbg)
{
    /* Windows 简化实现：单步到返回（通过多次 step） */
    if (!dbg || !dbg->running) return VD_ERR_STATE;
    return vd_step_internal(dbg);
}

vd_status_t vd_kill(vd_debugger_t *dbg)
{
    if (!dbg || dbg->pid <= 0) return VD_ERR_INVAL;
    if (dbg->h_process && dbg->h_process != INVALID_HANDLE_VALUE) {
        TerminateProcess(dbg->h_process, 1);
        CloseHandle(dbg->h_process);
        if (dbg->h_thread && dbg->h_thread != INVALID_HANDLE_VALUE)
            CloseHandle(dbg->h_thread);
    } else {
        DebugActiveProcessStop((DWORD)dbg->pid);
    }
    dbg->running = 0;
    dbg->pid = -1;
    dbg->h_process = INVALID_HANDLE_VALUE;
    dbg->h_thread = INVALID_HANDLE_VALUE;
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
    if (!dbg || !regs || !dbg->h_thread) return VD_ERR_INVAL;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;

    regs->rax = ctx.Rax; regs->rbx = ctx.Rbx; regs->rcx = ctx.Rcx; regs->rdx = ctx.Rdx;
    regs->rsi = ctx.Rsi; regs->rdi = ctx.Rdi; regs->rbp = ctx.Rbp; regs->rsp = ctx.Rsp;
    regs->r8 = ctx.R8; regs->r9 = ctx.R9; regs->r10 = ctx.R10; regs->r11 = ctx.R11;
    regs->r12 = ctx.R12; regs->r13 = ctx.R13; regs->r14 = ctx.R14; regs->r15 = ctx.R15;
    regs->rip = ctx.Rip;
    regs->eflags = ctx.EFlags;
    regs->cs = regs->ss = regs->ds = regs->es = regs->fs = regs->gs = 0;
    regs->fs_base = regs->gs_base = 0;
    regs->orig_rax = 0;
    return VD_OK;
}

vd_status_t vd_set_reg(vd_debugger_t *dbg, const char *name, unsigned long long value)
{
    if (!dbg || !name || !dbg->h_thread) return VD_ERR_INVAL;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;

#define SET(n) else if (strcmp(name, #n) == 0) ctx.n = value
    if (0) ;
    SET(Rax); SET(Rbx); SET(Rcx); SET(Rdx); SET(Rsi); SET(Rdi);
    SET(Rbp); SET(Rsp); SET(R8); SET(R9); SET(R10); SET(R11);
    SET(R12); SET(R13); SET(R14); SET(R15); SET(Rip);
    else return VD_ERR_NOTFOUND;
#undef SET

    if (!SetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;
    return VD_OK;
}

/* 整体写回寄存器：注入和 vd_call 都要靠它临时切上下文。
   Windows 是"改完整个 CONTEXT 再 SetThreadContext"，和 ptrace 的
   SETREGS 一个意思，但必须把 ContextFlags 置全，否则部分字段不生效。 */
vd_status_t vd_set_regs(vd_debugger_t *dbg, const vd_regs_t *regs)
{
    if (!dbg || !regs || !dbg->h_thread) return VD_ERR_INVAL;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;

    ctx.Rax = regs->rax; ctx.Rbx = regs->rbx; ctx.Rcx = regs->rcx; ctx.Rdx = regs->rdx;
    ctx.Rsi = regs->rsi; ctx.Rdi = regs->rdi; ctx.Rbp = regs->rbp; ctx.Rsp = regs->rsp;
    ctx.R8  = regs->r8;  ctx.R9  = regs->r9;  ctx.R10 = regs->r10; ctx.R11 = regs->r11;
    ctx.R12 = regs->r12; ctx.R13 = regs->r13; ctx.R14 = regs->r14; ctx.R15 = regs->r15;
    ctx.Rip = regs->rip;
    ctx.EFlags = (DWORD)regs->eflags;

    if (!SetThreadContext(dbg->h_thread, &ctx)) return VD_ERR_SYSCALL;
    return VD_OK;
}

/* ------------------------------------------------------------------ */
/* 内存                                                                */
/* ------------------------------------------------------------------ */

vd_status_t vd_read_mem(const vd_debugger_t *dbg, unsigned long long addr,
                        void *buf, size_t len)
{
    if (!dbg || !buf || !dbg->h_process) return VD_ERR_INVAL;
    SIZE_T read = 0;
    return ReadProcessMemory(dbg->h_process, (LPCVOID)(ULONG_PTR)addr, buf, len, &read) ? VD_OK : VD_ERR_SYSCALL;
}

vd_status_t vd_write_mem(vd_debugger_t *dbg, unsigned long long addr,
                         const void *buf, size_t len)
{
    if (!dbg || !buf || !dbg->h_process) return VD_ERR_INVAL;
    SIZE_T written = 0;
    return WriteProcessMemory(dbg->h_process, (LPVOID)(ULONG_PTR)addr, buf, len, &written) ? VD_OK : VD_ERR_SYSCALL;
}
